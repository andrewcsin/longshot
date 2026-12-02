//! OptiScaler's shortcut keys: the profile's `optiscaler_keys` (the player's, chosen in the launcher) and the four lines
//! of OptiScaler's settings (`OptiScaler.ini` beside the game, crate::runtimes::OPTISCALER_INI_NAME) each play sets to
//! them, every other line kept as it is (OptiScaler saves its own settings there).
//!
//! OptiScaler's own defaults (Insert, Page Up, Page Down, End) are all keys Longshot uses (Insert opens Longshot's
//! menu), so a game folder with OptiScaler never keeps them: its keys are the profile's, else F7, F8, F6 and F5.

use std::path::Path;

/// No shortcut: OptiScaler's `-1`.
pub const NONE: i32 = -1;

/// OptiScaler's four shortcut keys, each a Windows virtual-key code (`1..=254`) or [`NONE`].
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Keys {
    /// Opens OptiScaler's menu (`ShortcutKey`). Default F7 (0x76).
    pub menu: i32,
    /// Shows its frame rate overlay (`FpsShortcutKey`). Default F8 (0x77).
    pub fps: i32,
    /// Cycles the overlay's kind (`FpsCycleShortcutKey`). Default F6 (0x75).
    pub fps_cycle: i32,
    /// Turns its frame generation on or off (`FGShortcutKey`). Default F5 (0x74).
    pub frame_generation: i32,
}

impl Default for Keys {
    fn default() -> Keys {
        Keys { menu: 0x76, fps: 0x77, fps_cycle: 0x75, frame_generation: 0x74 }
    }
}

/// The profile's names of the keys (`optiscaler_keys`' members) and OptiScaler's (its lines in `[Menu]`), in order.
pub const NAMES: [(&str, &str); 4] = [
    ("menu", "ShortcutKey"),
    ("fps", "FpsShortcutKey"),
    ("fps_cycle", "FpsCycleShortcutKey"),
    ("frame_generation", "FGShortcutKey"),
];

impl Keys {
    /// The key of profile name `name` ([`NAMES`]).
    fn get(&self, name: &str) -> i32 {
        match name {
            "menu" => self.menu,
            "fps" => self.fps,
            "fps_cycle" => self.fps_cycle,
            _ => self.frame_generation,
        }
    }

    fn set(&mut self, name: &str, key: i32) {
        match name {
            "menu" => self.menu = key,
            "fps" => self.fps = key,
            "fps_cycle" => self.fps_cycle = key,
            _ => self.frame_generation = key,
        }
    }

    /// The profile's `optiscaler_keys` (its JSON text, `None` when it has none): an object of the four names
    /// ([`NAMES`]), each a virtual-key code or `-1`; a name missing (or the key, or `null`) is its default, a name
    /// this builder does not know is left as it is. Else why not.
    pub fn parse(raw: Option<&str>) -> std::result::Result<Keys, String> {
        let mut keys = Keys::default();
        let Some(raw) = raw.filter(|r| r.trim() != "null") else { return Ok(keys) };
        let value: serde_json::Value = serde_json::from_str(raw).map_err(|e| e.to_string())?;
        let Some(object) = value.as_object() else { return Err(format!("{raw} is not an object")) };
        for (name, _) in NAMES {
            match object.get(name) {
                None | Some(serde_json::Value::Null) => {}
                Some(v) => match v.as_i64() {
                    Some(k) if k == i64::from(NONE) || (1..=254).contains(&k) => keys.set(name, k as i32),
                    _ => return Err(format!("its {name:?} is {v}, not a virtual-key code (1 to 254) or -1")),
                },
            }
        }
        Ok(keys)
    }
}

/// A key as OptiScaler's settings write it: `0x76`, or `-1`.
pub fn ini_value(key: i32) -> String {
    if key < 0 { NONE.to_string() } else { format!("0x{key:02X}") }
}

/// OptiScaler's settings `text` with its four shortcut lines in `[Menu]` set to `keys` (each line there of those
/// names; one it lacks put right under the section's name; no `[Menu]`: one added at the end), every other line as it
/// was, each line's ending (LF or CRLF) kept.
pub fn set_keys(text: &str, keys: &Keys) -> String {
    let eol = if text.contains("\r\n") { "\r\n" } else { "\n" };
    let mut out = String::with_capacity(text.len() + 128);
    let mut in_menu = false;
    let mut seen = [false; 4];
    let mut menu_header: Option<usize> = None;
    for line in text.split_inclusive('\n') {
        let body = line.trim_end_matches(['\n', '\r']);
        let ending = &line[body.len()..];
        let t = body.trim();
        if t.starts_with('[') && t.ends_with(']') {
            in_menu = t[1..t.len() - 1].trim().eq_ignore_ascii_case("Menu");
            out.push_str(line);
            if in_menu && menu_header.is_none() {
                if ending.is_empty() {
                    out.push_str(eol);
                }
                menu_header = Some(out.len());
            }
            continue;
        }
        if in_menu
            && !t.starts_with(';')
            && !t.starts_with('#')
            && let Some((name, _)) = t.split_once('=')
            && let Some(i) = NAMES.iter().position(|(_, ini)| name.trim().eq_ignore_ascii_case(ini))
        {
            let (profile, ini) = NAMES[i];
            seen[i] = true;
            out.push_str(&format!("{ini}={}{ending}", ini_value(keys.get(profile))));
            continue;
        }
        out.push_str(line);
    }
    let missing: String = NAMES
        .iter()
        .zip(seen)
        .filter(|(_, s)| !s)
        .map(|((profile, ini), _)| format!("{ini}={}{eol}", ini_value(keys.get(profile))))
        .collect();
    if missing.is_empty() {
        return out;
    }
    match menu_header {
        Some(at) => out.insert_str(at, &missing),
        None => {
            if !out.is_empty() && !out.ends_with('\n') {
                out.push_str(eol);
            }
            out.push_str(&format!("[Menu]{eol}{missing}"));
        }
    }
    out
}

/// Game folder `out`'s OptiScaler settings ([`crate::runtimes::OPTISCALER_INI_NAME`]) with its shortcut lines set to
/// `keys` ([`set_keys`]), written whole (never half) and only when they change: whether it was written. None there:
/// nothing (`Ok(false)`).
pub fn apply(out: &Path, keys: &Keys) -> std::result::Result<bool, String> {
    let path = out.join(crate::runtimes::OPTISCALER_INI_NAME);
    let bytes = match std::fs::read(&path) {
        Ok(b) => b,
        Err(e) if e.kind() == std::io::ErrorKind::NotFound => return Ok(false),
        Err(e) => return Err(format!("{}: {e}", path.display())),
    };
    // (a byte order mark kept as it was; the rest must be UTF-8, which is written back byte for byte: a file that is
    // not is left alone rather than changed elsewhere)
    let (bom, rest) = match bytes.strip_prefix(b"\xEF\xBB\xBF") {
        Some(r) => (&b"\xEF\xBB\xBF"[..], r),
        None => (&b""[..], &bytes[..]),
    };
    let Ok(text) = std::str::from_utf8(rest) else {
        return Err(format!("{} is not UTF-8 text: its shortcut keys are left as they are", path.display()));
    };
    let new = set_keys(text, keys);
    if new == text {
        return Ok(false);
    }
    let mut whole = bom.to_vec();
    whole.extend_from_slice(new.as_bytes());
    build_core::fsx::write_atomic(&path, &whole).map_err(|e| format!("{}: {e}", path.display()))?;
    Ok(true)
}

#[cfg(test)]
mod tests {
    use super::*;

    /// OptiScaler v0.9.5's `[Menu]` as its OptiScaler.ini has it (comments shortened), between two other sections.
    const SHIPPED: &str = "[Libraries]\nNukemsFgLibrary=auto\n\n[Menu]\n; Shortcut key for opening menu\n; -1 -> No \
                           shortcut key\nShortcutKey=auto\n\nExtendedLimits=auto\n; Shortcut key for FPS overlay\n\
                           FpsShortcutKey=auto\nFpsCycleShortcutKey=auto\nFGShortcutKey=auto\n\n[Spoofing]\n\
                           ShortcutKey=0x2D\n";

    #[test]
    fn the_profile_s_keys_are_read_with_their_defaults_never_longshot_s() {
        let d = Keys::default();
        assert_eq!((d.menu, d.fps, d.fps_cycle, d.frame_generation), (0x76, 0x77, 0x75, 0x74), "F7 F8 F6 F5");
        // (OptiScaler's own: Insert, Page Up, Page Down, End: Longshot's menu and its navigation)
        for longshot in [0x2D, 0x21, 0x22, 0x23, 0x70, 0x1B] {
            assert!(![d.menu, d.fps, d.fps_cycle, d.frame_generation].contains(&longshot), "{longshot:#x}");
        }
        assert_eq!(Keys::parse(None), Ok(d), "no key: the defaults");
        assert_eq!(Keys::parse(Some("null")), Ok(d));
        assert_eq!(Keys::parse(Some("{}")), Ok(d), "each missing: its default");
        let k = Keys::parse(Some(r#"{"menu": 121, "fps": -1, "frame_generation": null, "later": 3}"#)).unwrap();
        assert_eq!(k, Keys { menu: 0x79, fps: NONE, ..d }, "F10 menu, no fps key, the rest default, unknown left");
        for bad in [r#"{"menu": 0}"#, r#"{"menu": 255}"#, r#"{"menu": -2}"#, r#"{"menu": "F7"}"#, r#"[118]"#, "x"] {
            assert!(Keys::parse(Some(bad)).is_err(), "{bad}");
        }
    }

    #[test]
    fn each_play_sets_only_the_four_shortcut_lines_of_menu() {
        let keys = Keys { menu: 0x76, fps: 0x77, fps_cycle: NONE, frame_generation: 0x74 };
        let got = set_keys(SHIPPED, &keys);
        let want = SHIPPED
            .replace("ShortcutKey=auto\n\nExtended", "ShortcutKey=0x76\n\nExtended")
            .replace("FpsShortcutKey=auto", "FpsShortcutKey=0x77")
            .replace("FpsCycleShortcutKey=auto", "FpsCycleShortcutKey=-1")
            .replace("FGShortcutKey=auto", "FGShortcutKey=0x74");
        assert_eq!(got, want, "comments, other lines and another section's ShortcutKey kept");
        assert_eq!(set_keys(&got, &keys), got, "again: the same");
        // (OptiScaler's own save may write CRLF, a key's case, spaces: each line's ending kept)
        let saved = SHIPPED.replace("ShortcutKey=auto\n\nExt", "shortcutkey = 0x2D\r\n\r\nExt");
        let got = set_keys(&saved, &keys);
        assert!(got.contains("[Menu]\n; Shortcut key for opening menu\n; -1 -> No shortcut key\nShortcutKey=0x76\r\n"));
        assert!(got.ends_with("[Spoofing]\nShortcutKey=0x2D\n"), "not [Menu]'s: kept");
    }

    #[test]
    fn a_shortcut_line_missing_is_put_in_menu_and_a_file_with_no_menu_gets_one() {
        let keys = Keys::default();
        let got = set_keys("[Menu]\r\nFpsShortcutKey=auto\r\n[Log]\r\nLogLevel=2", &keys);
        assert_eq!(
            got,
            "[Menu]\r\nShortcutKey=0x76\r\nFpsCycleShortcutKey=0x75\r\nFGShortcutKey=0x74\r\nFpsShortcutKey=0x77\r\n\
             [Log]\r\nLogLevel=2"
        );
        let got = set_keys("[Log]\nLogLevel=2", &keys);
        assert_eq!(
            got,
            "[Log]\nLogLevel=2\n[Menu]\nShortcutKey=0x76\nFpsShortcutKey=0x77\nFpsCycleShortcutKey=0x75\n\
             FGShortcutKey=0x74\n"
        );
        assert_eq!(set_keys("[Menu]", &keys).lines().count(), 5, "a header with no line end");
    }

    #[test]
    fn the_game_folder_s_settings_are_written_only_when_they_change_and_kept_whole() {
        let d = crate::scratch("optiscaler-keys");
        let keys = Keys::default();
        assert_eq!(apply(&d, &keys), Ok(false), "no settings there: nothing made");
        let ini = d.join(crate::runtimes::OPTISCALER_INI_NAME);
        let with_bom = [&b"\xEF\xBB\xBF"[..], SHIPPED.as_bytes()].concat();
        std::fs::write(&ini, &with_bom).unwrap();
        assert_eq!(apply(&d, &keys), Ok(true));
        let written = std::fs::read(&ini).unwrap();
        assert!(written.starts_with(b"\xEF\xBB\xBF[Libraries]"), "its byte order mark kept");
        assert!(String::from_utf8_lossy(&written).contains("\nShortcutKey=0x76\n"));
        assert_eq!(apply(&d, &keys), Ok(false), "the same keys: not written again");
        std::fs::write(&ini, b"[Menu]\nShortcutKey=\xff\n").unwrap();
        assert!(apply(&d, &keys).is_err(), "not UTF-8: left alone");
        assert_eq!(std::fs::read(&ini).unwrap(), b"[Menu]\nShortcutKey=\xff\n");
        let _ = std::fs::remove_dir_all(&d);
    }
}
