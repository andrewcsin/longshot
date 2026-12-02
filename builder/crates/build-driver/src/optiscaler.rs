//! OptiScaler, as the game turns it on and the builder keeps its keys clear of Longshot's.
//!
//! The player turns OptiScaler on in the game's own menu (Graphics: the settings line `optiscaler=1`, [`SETTING`], in
//! the profile's `settings.ini`); its DLL loads at the game's start, so the builder reads that line before each play
//! and build and places or takes out OptiScaler's files (crate::runtimes::fetch_optiscaler) for the next start.
//!
//! OptiScaler's own shortcut keys (Insert, Page Up, Page Down, End) are all keys Longshot uses (Insert opens Longshot's
//! menu). So the four shortcut lines of its settings (`OptiScaler.ini` beside the game,
//! crate::runtimes::OPTISCALER_INI_NAME) are set when the builder places it, and checked before each play: a line
//! missing, `auto`, unreadable or one of Longshot's keys ([`LONGSHOT_KEYS`]) becomes its default ([`KEYS`]: F5 opens
//! OptiScaler's menu, F6 turns its frame generation on or off, its frame rate overlay keys none); any other key is the
//! player's (the game's Controls rows set the menu and frame generation keys) and stays. Every other line is kept as it
//! is: OptiScaler saves its own settings there.
//!
//! A player's own OptiScaler (one they put beside the game by hand) is set aside while the setting is off and put
//! back when it is on ([`set_aside`]), so Off means off for every copy.

use std::path::Path;

/// The game's settings line that turns OptiScaler on (`optiscaler=1`; `0` or none: off), the Graphics row's key.
pub const SETTING: &str = "optiscaler";

/// No shortcut: OptiScaler's `-1`.
pub const NONE: i32 = -1;

/// OptiScaler's four shortcut lines of `[Menu]` and the key each gets when it has none of its own a player may keep.
pub const KEYS: [(&str, i32); 4] = [
    // (F5: its menu)
    ("ShortcutKey", 0x74),
    // (F6: its frame generation on or off)
    ("FGShortcutKey", 0x75),
    // (none: Longshot has its own frame rate counter, and OptiScaler's defaults, Page Up and Page Down, are Longshot's)
    ("FpsShortcutKey", NONE),
    ("FpsCycleShortcutKey", NONE),
];

/// The Windows virtual-key codes Longshot uses that OptiScaler's keys must not be: Insert, F1 and Esc (Longshot's menu),
/// Home (its Debug tab), Page Up, Page Down and End (the menu's), F10 and F11. The game's Controls rows refuse them too
/// (gpu/vk/foreign_dlls.h's key_clashes).
pub const LONGSHOT_KEYS: [i32; 9] = [0x2D, 0x70, 0x1B, 0x24, 0x21, 0x22, 0x23, 0x79, 0x7A];

/// Whether the settings file at `settings` turns OptiScaler on: its `optiscaler=` line ([`SETTING`]) is `1` (the last
/// one, as the game reads them). No file, no line, or another value: off.
pub fn chosen(settings: &Path) -> bool {
    let Ok(text) = std::fs::read_to_string(settings) else { return false };
    let mut on = false;
    for line in text.lines() {
        if let Some((k, v)) = line.split_once('=')
            && k.trim() == SETTING
        {
            on = v.trim() == "1";
        }
    }
    on
}

/// A key as OptiScaler's settings write it: `0x74`, or `-1`.
pub fn ini_value(key: i32) -> String {
    if key < 0 { NONE.to_string() } else { format!("0x{key:02X}") }
}

/// A shortcut line's value as a key OptiScaler reads (`0x74`, `116` or `-1`), `None` when it is not one (`auto`,
/// empty, out of range).
fn key_of(value: &str) -> Option<i32> {
    let v = value.trim();
    let k = match v.strip_prefix("0x").or_else(|| v.strip_prefix("0X")) {
        Some(hex) => i64::from_str_radix(hex, 16).ok()?,
        None => v.parse::<i64>().ok()?,
    };
    (k == i64::from(NONE) || (1..=254).contains(&k)).then_some(k as i32)
}

/// The key a shortcut line keeps: its own when it is one and not Longshot's, else `default`.
fn settled(value: &str, default: i32) -> i32 {
    key_of(value).filter(|k| !LONGSHOT_KEYS.contains(k)).unwrap_or(default)
}

/// OptiScaler's settings `text` with its four shortcut lines in `[Menu]` settled ([`KEYS`]: a player's key kept, any
/// other the default; one it lacks put right under the section's name; no `[Menu]`: one added at the end), every other
/// line as it was, each line's ending (LF or CRLF) kept.
pub fn settle_keys(text: &str) -> String {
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
            && let Some((name, value)) = t.split_once('=')
            && let Some(i) = KEYS.iter().position(|(ini, _)| name.trim().eq_ignore_ascii_case(ini))
        {
            let (ini, default) = KEYS[i];
            seen[i] = true;
            let key = settled(value, default);
            // (a line already as it would be written stays byte for byte)
            if key_of(value) == Some(key) {
                out.push_str(line);
            } else {
                out.push_str(&format!("{ini}={}{ending}", ini_value(key)));
            }
            continue;
        }
        out.push_str(line);
    }
    let missing: String = KEYS
        .iter()
        .zip(seen)
        .filter(|(_, s)| !s)
        .map(|((ini, default), _)| format!("{ini}={}{eol}", ini_value(*default)))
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

/// Game folder `out`'s OptiScaler settings ([`crate::runtimes::OPTISCALER_INI_NAME`]) with its shortcut lines settled
/// ([`settle_keys`]), written whole (never half) and only when they change: whether it was written. None there:
/// nothing (`Ok(false)`).
pub fn apply(out: &Path) -> std::result::Result<bool, String> {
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
    let new = settle_keys(text);
    if new == text {
        return Ok(false);
    }
    let mut whole = bom.to_vec();
    whole.extend_from_slice(new.as_bytes());
    build_core::fsx::write_atomic(&path, &whole).map_err(|e| format!("{}: {e}", path.display()))?;
    Ok(true)
}

// ---- a player's own OptiScaler, set aside while the game's setting is off

/// The names a player's own OptiScaler goes beside longshot.exe under that the game loads at its start: the DLLs
/// longshot.exe imports (build-compile's link: winmm, winhttp, dbghelp).
pub const PROXY_NAMES: [&str; 3] = ["winmm.dll", "winhttp.dll", "dbghelp.dll"];

/// What a player's own OptiScaler is renamed to while the setting is off: `<name>.off` (`winmm.dll.off`).
pub const ASIDE: &str = ".off";

/// One thing [`set_aside`] did or could not do, to say: a warning's code (`optiscaler_aside_taken`: a name is in the way;
/// `optiscaler_aside_failed`: a rename was refused, a file in use) or none for a plain log line.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Said {
    /// The warning's code, or `None` for a log line.
    pub code: Option<&'static str>,
    /// Its words.
    pub text: String,
}

impl Said {
    fn log(text: String) -> Said {
        Said { code: None, text }
    }
}

/// Whether a DLL's bytes say they are OptiScaler: a version resource (`VS_VERSION_INFO`) whose ProductName or
/// FileDescription names it, any case (as the game's gpu/vk/foreign_dlls.cpp is_optiscaler judges a loaded DLL).
pub fn says_optiscaler(bytes: &[u8]) -> bool {
    let utf16 = |s: &str| -> Vec<u8> { s.encode_utf16().flat_map(u16::to_le_bytes).collect() };
    let find = |hay: &[u8], needle: &[u8]| hay.windows(needle.len()).position(|w| w == needle);
    let Some(at) = find(bytes, &utf16("VS_VERSION_INFO")) else { return false };
    // (the strings follow the fixed part within the resource: 64 KB is a version resource's most)
    let info = &bytes[at..bytes.len().min(at + 0x10000)];
    for key in ["ProductName", "FileDescription"] {
        let mut name = utf16(key);
        name.extend([0, 0]);
        let Some(k) = find(info, &name) else { continue };
        // (the value after its key's padding, UTF-16 up to its NUL)
        let mut i = k + name.len();
        while i + 1 < info.len() && info[i] == 0 && info[i + 1] == 0 {
            i += 2;
        }
        let units: Vec<u16> = info[i..]
            .as_chunks::<2>()
            .0
            .iter()
            .map(|c| u16::from_le_bytes(*c))
            .take_while(|&u| u != 0)
            .take(260)
            .collect();
        if String::from_utf16_lossy(&units).to_lowercase().contains("optiscaler") {
            return true;
        }
    }
    false
}

/// A player's own OptiScaler in game folder `out` set aside while the game's setting is off (`on` false), put back when
/// it is on, `aside` the names the builder set aside before (the record's `optiscaler_aside`); the names set aside now
/// and what to say. Off: each [`PROXY_NAMES`] file there that the builder did not put there (crate::folder::ours) and
/// that says it is OptiScaler ([`says_optiscaler`]) is renamed to `<name>.off`, in one rename, and nothing else of it
/// (its settings, fakenvapi: with its DLL aside nothing loads them). On: each one the builder set aside is renamed back
/// when its name is free (then the build keeps it as the player's: crate::runtimes::fetch_optiscaler's `kept`). A name
/// in the way, or a rename refused (a file in use), leaves both as they are, said; never more than that.
pub fn set_aside(out: &Path, on: bool, aside: &[String]) -> (Vec<String>, Vec<Said>) {
    let mut now: Vec<String> = Vec::new();
    let mut said = Vec::new();
    let off_name = |name: &str| format!("{name}{ASIDE}");
    if on {
        for name in aside {
            let (dll, off) = (out.join(name), out.join(off_name(name)));
            if !off.is_file() {
                continue; // (gone: the player's to have removed)
            }
            if dll.exists() {
                said.push(Said {
                    code: Some("optiscaler_aside_taken"),
                    text: format!(
                        "your OptiScaler is still set aside as {}: {name} is there already, so both are left as they are",
                        off_name(name)
                    ),
                });
                now.push(name.clone());
                continue;
            }
            match std::fs::rename(&off, &dll) {
                Ok(()) => said.push(Said::log(format!("your OptiScaler put back as {name} (OptiScaler is on)"))),
                Err(e) => {
                    said.push(Said {
                        code: Some("optiscaler_aside_failed"),
                        text: format!("{} could not be put back as {name} ({e}): left as it is", off_name(name)),
                    });
                    now.push(name.clone());
                }
            }
        }
        return (now, said);
    }
    // (off: those set aside before stay so, and any other of the player's is set aside now)
    now.extend(aside.iter().filter(|n| out.join(off_name(n)).is_file()).cloned());
    for name in PROXY_NAMES {
        let (dll, off) = (out.join(name), out.join(off_name(name)));
        if !dll.is_file() || crate::folder::ours(out, &dll) || now.iter().any(|n| n == name) {
            continue;
        }
        if !std::fs::read(&dll).is_ok_and(|b| says_optiscaler(&b)) {
            continue; // (never a DLL that is not OptiScaler)
        }
        if off.exists() {
            said.push(Said {
                code: Some("optiscaler_aside_taken"),
                text: format!(
                    "your OptiScaler ({name}) stays in the game although OptiScaler is off: {} is there already",
                    off_name(name)
                ),
            });
            continue;
        }
        match std::fs::rename(&dll, &off) {
            Ok(()) => {
                said.push(Said::log(format!(
                    "your OptiScaler set aside as {} while OptiScaler is off (back when it is on)",
                    off_name(name)
                )));
                now.push(name.to_string());
            }
            Err(e) => said.push(Said {
                code: Some("optiscaler_aside_failed"),
                text: format!("your OptiScaler ({name}) could not be set aside ({e}): it stays in the game"),
            }),
        }
    }
    (now, said)
}

/// [`Said`]s said through `r`: each warning with its code, the rest logged.
pub fn tell(said: &[Said], r: &build_core::report::Reporter) {
    for s in said {
        match s.code {
            Some("optiscaler_aside_taken") => r.warn("optiscaler_aside_taken", s.text.clone()),
            Some(_) => r.warn("optiscaler_aside_failed", s.text.clone()),
            None => r.log(s.text.clone()),
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    /// A stand-in DLL whose version resource's `key` is `value`.
    fn dll(key: &str, value: &str) -> Vec<u8> {
        let utf16 = |s: &str| -> Vec<u8> { s.encode_utf16().flat_map(u16::to_le_bytes).collect() };
        let mut b = b"MZ\x90\0 code and data ".to_vec();
        b.extend(utf16("VS_VERSION_INFO"));
        b.extend([0; 6]);
        b.extend(utf16("StringFileInfo"));
        b.extend([0; 2]);
        b.extend(utf16(key));
        b.extend([0; 4]);
        b.extend(utf16(value));
        b.extend([0; 2]);
        b
    }

    #[test]
    fn a_dll_is_optiscaler_by_its_version_strings_alone() {
        assert!(says_optiscaler(&dll("ProductName", "OptiScaler")));
        assert!(says_optiscaler(&dll("FileDescription", "optiscaler 0.9.5")));
        assert!(!says_optiscaler(&dll("ProductName", "Microsoft Windows Operating System")));
        assert!(!says_optiscaler(&dll("Comments", "made for OptiScaler")), "another string");
        assert!(!says_optiscaler(b"OptiScaler as plain bytes, no version resource"));
    }

    #[test]
    fn a_player_s_own_optiscaler_is_set_aside_while_off_and_put_back_when_on() {
        let d = crate::scratch("optiscaler-aside");
        let (winmm, off) = (d.join("winmm.dll"), d.join("winmm.dll.off"));
        let theirs = dll("ProductName", "OptiScaler");
        std::fs::write(&winmm, &theirs).unwrap();
        std::fs::write(d.join("dbghelp.dll"), dll("ProductName", "ReShade")).unwrap();
        std::fs::write(d.join("OptiScaler.ini"), "[Menu]\n").unwrap();
        // (off: theirs set aside in one rename, recorded; another DLL, and OptiScaler's other files, left)
        let (aside, said) = set_aside(&d, false, &[]);
        assert_eq!(aside, ["winmm.dll"]);
        assert!(!winmm.exists() && std::fs::read(&off).unwrap() == theirs);
        assert!(d.join("dbghelp.dll").is_file() && d.join("OptiScaler.ini").is_file());
        assert_eq!(said.len(), 1);
        assert_eq!(said[0].code, None, "{said:?}");
        // (off again: nothing to do, still recorded)
        assert_eq!(set_aside(&d, false, &aside), (aside.clone(), Vec::new()));
        // (on: put back, no longer recorded)
        let (back, said) = set_aside(&d, true, &aside);
        assert!(back.is_empty() && winmm.is_file() && !off.exists(), "{said:?}");
        // (on with its name taken: both left, said with a code, still recorded)
        std::fs::rename(&winmm, &off).unwrap();
        std::fs::write(&winmm, b"something else").unwrap();
        let (kept, said) = set_aside(&d, true, &aside);
        assert_eq!(kept, ["winmm.dll"]);
        assert_eq!(said[0].code, Some("optiscaler_aside_taken"));
        assert_eq!(std::fs::read(&winmm).unwrap(), b"something else");
        // (off with `.off` taken by another file: theirs stays in the game, said)
        std::fs::write(&winmm, &theirs).unwrap();
        let (none, said) = set_aside(&d, false, &[]);
        assert!(none.is_empty() && winmm.is_file());
        assert_eq!(said[0].code, Some("optiscaler_aside_taken"));
        // (on with the `.off` gone, the player's own doing: forgotten)
        std::fs::remove_file(&off).unwrap();
        assert_eq!(set_aside(&d, true, &aside), (Vec::new(), Vec::new()));
        let _ = std::fs::remove_dir_all(&d);
    }

    #[test]
    fn the_builder_s_own_optiscaler_is_never_set_aside() {
        let d = crate::scratch("optiscaler-aside-ours");
        let theirs = dll("ProductName", "OptiScaler");
        let src = d.join("src.dll");
        std::fs::write(&src, &theirs).unwrap();
        crate::folder::install(&d, &[(src, d.join("winmm.dll"))], &[], &[]).unwrap();
        assert!(crate::folder::ours(&d, &d.join("winmm.dll")));
        assert_eq!(set_aside(&d, false, &[]), (Vec::new(), Vec::new()), "the build takes its own out");
        assert!(d.join("winmm.dll").is_file());
        let _ = std::fs::remove_dir_all(&d);
    }

    /// OptiScaler v0.9.5's `[Menu]` as its OptiScaler.ini has it (comments shortened), between two other sections.
    const SHIPPED: &str = "[Libraries]\nNukemsFgLibrary=auto\n\n[Menu]\n; Shortcut key for opening menu\n; -1 -> No \
                           shortcut key\nShortcutKey=auto\n\nExtendedLimits=auto\n; Shortcut key for FPS overlay\n\
                           FpsShortcutKey=auto\nFpsCycleShortcutKey=auto\nFGShortcutKey=auto\n\n[Spoofing]\n\
                           ShortcutKey=0x2D\n";

    #[test]
    fn the_keys_placed_are_f5_and_f6_never_longshot_s_and_the_overlay_s_none() {
        let got = settle_keys(SHIPPED);
        let want = SHIPPED
            .replace("ShortcutKey=auto\n\nExtended", "ShortcutKey=0x74\n\nExtended")
            .replace("FpsShortcutKey=auto", "FpsShortcutKey=-1")
            .replace("FpsCycleShortcutKey=auto", "FpsCycleShortcutKey=-1")
            .replace("FGShortcutKey=auto", "FGShortcutKey=0x75");
        assert_eq!(got, want, "comments, other lines and another section's ShortcutKey kept");
        assert_eq!(settle_keys(&got), got, "again: the same");
        for (_, default) in KEYS {
            assert!(!LONGSHOT_KEYS.contains(&default), "{default:#x}");
        }
    }

    #[test]
    fn a_player_s_key_is_kept_and_one_of_longshot_s_or_unreadable_goes_back_to_its_default() {
        let ini = |menu: &str, fg: &str, fps: &str| {
            format!(
                "[Menu]\r\nShortcutKey={menu}\r\nFGShortcutKey={fg}\r\nFpsShortcutKey={fps}\r\nFpsCycleShortcutKey=-1\r\n"
            )
        };
        // (the game's Controls rows: F2 and Pause, as hex or decimal, kept byte for byte; -1, none, kept)
        for (menu, fg, fps) in
            [("0x71", "0x13", "-1"), ("113", "19", "-1"), ("-1", "-1", "-1"), ("0x72", "0x75", "0x77")]
        {
            assert_eq!(settle_keys(&ini(menu, fg, fps)), ini(menu, fg, fps), "{menu} {fg} {fps}");
        }
        // (Insert, Home, End, Page Up and Page Down, F10, F11; auto; nothing; another word: their defaults, CRLF kept)
        for (menu, fg, fps) in
            [("0x2D", "0x24", "0x21"), ("auto", "", "0x22"), ("F7", "0x7A", "0x23"), ("0", "300", "45")]
        {
            assert_eq!(settle_keys(&ini(menu, fg, fps)), ini("0x74", "0x75", "-1"), "{menu} {fg} {fps}");
        }
        assert_eq!(
            settle_keys("[menu]\nshortcutkey = 0x79\n"),
            "[menu]\nFGShortcutKey=0x75\nFpsShortcutKey=-1\nFpsCycleShortcutKey=-1\nShortcutKey=0x74\n",
            "names in any case; F10 is Longshot's"
        );
    }

    #[test]
    fn a_shortcut_line_missing_is_put_in_menu_and_a_file_with_no_menu_gets_one() {
        assert_eq!(
            settle_keys("[Menu]\r\nFpsShortcutKey=auto\r\n[Log]\r\nLogLevel=2"),
            "[Menu]\r\nShortcutKey=0x74\r\nFGShortcutKey=0x75\r\nFpsCycleShortcutKey=-1\r\nFpsShortcutKey=-1\r\n\
             [Log]\r\nLogLevel=2"
        );
        assert_eq!(
            settle_keys("[Log]\nLogLevel=2"),
            "[Log]\nLogLevel=2\n[Menu]\nShortcutKey=0x74\nFGShortcutKey=0x75\nFpsShortcutKey=-1\nFpsCycleShortcutKey=-1\n"
        );
        assert_eq!(settle_keys("[Menu]").lines().count(), 5, "a header with no line end");
    }

    #[test]
    fn the_game_s_setting_turns_it_on_and_the_folder_s_settings_are_written_only_when_they_change() {
        let d = crate::scratch("optiscaler-keys");
        let settings = d.join("settings.ini");
        assert!(!chosen(&settings), "no file: off");
        for (text, on) in [
            ("ultrawide=1\noptiscaler=1\n", true),
            ("optiscaler=0\n", false),
            ("optiscaler = 1\r\n", true),
            ("optiscaler=1\noptiscaler=0\n", false),
            ("optiscaler_x=1\n", false),
            ("", false),
        ] {
            std::fs::write(&settings, text).unwrap();
            assert_eq!(chosen(&settings), on, "{text:?}");
        }
        assert_eq!(apply(&d), Ok(false), "no OptiScaler settings there: nothing made");
        let ini = d.join(crate::runtimes::OPTISCALER_INI_NAME);
        std::fs::write(&ini, [&b"\xEF\xBB\xBF"[..], SHIPPED.as_bytes()].concat()).unwrap();
        assert_eq!(apply(&d), Ok(true));
        let written = std::fs::read(&ini).unwrap();
        assert!(written.starts_with(b"\xEF\xBB\xBF[Libraries]"), "its byte order mark kept");
        assert!(String::from_utf8_lossy(&written).contains("\nShortcutKey=0x74\n"));
        assert_eq!(apply(&d), Ok(false), "settled: not written again");
        std::fs::write(&ini, b"[Menu]\nShortcutKey=\xff\n").unwrap();
        assert!(apply(&d).is_err(), "not UTF-8: left alone");
        assert_eq!(std::fs::read(&ini).unwrap(), b"[Menu]\nShortcutKey=\xff\n");
        let _ = std::fs::remove_dir_all(&d);
    }
}
