//! OptiScaler, as the game turns it on and the builder keeps it clear of Longshot's keys and frame generation.
//!
//! The player turns OptiScaler on in the game's own menu (Graphics: the settings line `optiscaler=1`, [`SETTING`], in
//! the profile's `settings.ini`); its DLL loads at the game's start, so the builder reads that line before each play
//! and build and places or takes out OptiScaler's files (crate::runtimes::fetch_optiscaler) for the next start.
//!
//! The lines of its settings (`OptiScaler.ini` beside the game, crate::runtimes::OPTISCALER_INI_NAME) that [`LINES`]
//! names are settled when the builder places it and before each play; every other line is kept as it is (OptiScaler
//! saves its own settings there):
//! - its menu key: F5, or the player's own (the game's Controls row sets it) unless it is missing, `auto`, unreadable or
//!   one of Longshot's ([`LONGSHOT_KEYS`]: OptiScaler's own defaults, Insert, Page Up, Page Down and End, all are);
//! - its frame rate overlay keys: none, or the player's own on the same terms (Longshot has its own counter);
//! - its frame generation: off, always, with no key to turn it on. On Vulkan its only frame generation is Nukem's
//!   (which the builder does not ship), which gives a black picture over Longshot's DLSS Frame Generation; Longshot's
//!   own FSR 3.1 and DLSS Frame Generation do that work.
//!
//! A player's own OptiScaler (one they put beside the game by hand) is set aside while the setting is off and put
//! back when it is on ([`set_aside`]), so Off means off for every copy.

use std::path::{Path, PathBuf};

/// The game's settings line that turns OptiScaler on (`optiscaler=1`; `0` or none: off), the Graphics row's key.
pub const SETTING: &str = "optiscaler";

/// No shortcut: OptiScaler's `-1`.
pub const NONE: i32 = -1;

/// What a settled line of OptiScaler's settings holds ([`LINES`]).
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Rule {
    /// A shortcut key: the player's own when it is one and not Longshot's, else this one.
    Key(i32),
    /// This value, whatever the line held.
    Fixed(&'static str),
}

/// The lines of OptiScaler's settings the builder settles: (section, name, [`Rule`]).
pub const LINES: [(&str, &str, Rule); 7] = [
    // (F5: its menu)
    ("Menu", "ShortcutKey", Rule::Key(0x74)),
    // (none: its frame generation stays off)
    ("Menu", "FGShortcutKey", Rule::Fixed("-1")),
    // (none: Longshot has its own frame rate counter, and OptiScaler's defaults, Page Up and Page Down, are Longshot's)
    ("Menu", "FpsShortcutKey", Rule::Key(NONE)),
    ("Menu", "FpsCycleShortcutKey", Rule::Key(NONE)),
    // (its frame generation off: no input taken, none made)
    ("FrameGen", "Enabled", Rule::Fixed("false")),
    ("FrameGen", "FGInput", Rule::Fixed("nofg")),
    ("FrameGen", "FGOutput", Rule::Fixed("nofg")),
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

/// The value a line under `rule` holds after it held `value`: `None` when it stays byte for byte.
fn settled(value: &str, rule: Rule) -> Option<String> {
    match rule {
        Rule::Key(default) => {
            let key = key_of(value).filter(|k| !LONGSHOT_KEYS.contains(k)).unwrap_or(default);
            (key_of(value) != Some(key)).then(|| ini_value(key))
        }
        Rule::Fixed(want) => (!value.trim().eq_ignore_ascii_case(want)).then(|| want.to_string()),
    }
}

/// The value a line under `rule` gets when it is missing.
fn written(rule: Rule) -> String {
    match rule {
        Rule::Key(default) => ini_value(default),
        Rule::Fixed(want) => want.to_string(),
    }
}

/// OptiScaler's settings `text` with the lines of [`LINES`] settled (a player's key kept where [`Rule::Key`] keeps it;
/// a line it lacks put right under its section's name; a section it lacks added at the end), every other line as it
/// was, each line's ending (LF or CRLF) kept.
pub fn settle(text: &str) -> String {
    let eol = if text.contains("\r\n") { "\r\n" } else { "\n" };
    let mut out = String::with_capacity(text.len() + 256);
    let mut section = String::new();
    let mut seen = [false; LINES.len()];
    // (where each section's lines it lacks go: right after its first header)
    let mut headers: Vec<(String, usize)> = Vec::new();
    for line in text.split_inclusive('\n') {
        let body = line.trim_end_matches(['\n', '\r']);
        let ending = &line[body.len()..];
        let t = body.trim();
        if t.starts_with('[') && t.ends_with(']') {
            section = t[1..t.len() - 1].trim().to_ascii_lowercase();
            out.push_str(line);
            if !headers.iter().any(|(s, _)| *s == section) {
                if ending.is_empty() {
                    out.push_str(eol);
                }
                headers.push((section.clone(), out.len()));
            }
            continue;
        }
        if !t.starts_with(';')
            && !t.starts_with('#')
            && let Some((name, value)) = t.split_once('=')
            && let Some(i) = LINES
                .iter()
                .position(|(s, n, _)| s.eq_ignore_ascii_case(&section) && name.trim().eq_ignore_ascii_case(n))
        {
            let (_, name, rule) = LINES[i];
            seen[i] = true;
            match settled(value, rule) {
                None => out.push_str(line),
                Some(v) => out.push_str(&format!("{name}={v}{ending}")),
            }
            continue;
        }
        out.push_str(line);
    }
    // (the lines missing, by section in LINES' order; put in from the last place back, so the earlier places hold)
    let mut inserts: Vec<(usize, String)> = Vec::new();
    let mut appended = String::new();
    let mut sections: Vec<&str> = LINES.iter().map(|(s, _, _)| *s).collect();
    sections.dedup();
    for s in sections {
        let missing: String = LINES
            .iter()
            .zip(seen)
            .filter(|((sec, _, _), seen)| *sec == s && !seen)
            .map(|((_, name, rule), _)| format!("{name}={}{eol}", written(*rule)))
            .collect();
        if missing.is_empty() {
            continue;
        }
        match headers.iter().find(|(h, _)| h.eq_ignore_ascii_case(s)) {
            Some(&(_, at)) => inserts.push((at, missing)),
            None => appended.push_str(&format!("[{s}]{eol}{missing}")),
        }
    }
    inserts.sort_by_key(|(at, _)| std::cmp::Reverse(*at));
    for (at, lines) in inserts {
        out.insert_str(at, &lines);
    }
    if !appended.is_empty() {
        if !out.is_empty() && !out.ends_with('\n') {
            out.push_str(eol);
        }
        out.push_str(&appended);
    }
    out
}

/// Game folder `out`'s OptiScaler settings ([`crate::runtimes::OPTISCALER_INI_NAME`]) with its shortcut lines settled
/// ([`settle`]), written whole (never half) and only when they change: whether it was written. None there:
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
    let new = settle(text);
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
    let (now, said, _) = set_aside_moving(out, on, aside);
    (now, said)
}

/// [`set_aside`], and the renames it made, each (from, to), in order: what [`undo`] takes back.
pub fn set_aside_moving(out: &Path, on: bool, aside: &[String]) -> (Vec<String>, Vec<Said>, Vec<(PathBuf, PathBuf)>) {
    let mut now: Vec<String> = Vec::new();
    let mut said = Vec::new();
    let mut moved = Vec::new();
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
                Ok(()) => {
                    said.push(Said::log(format!("your OptiScaler put back as {name} (OptiScaler is on)")));
                    moved.push((off, dll));
                }
                Err(e) => {
                    said.push(Said {
                        code: Some("optiscaler_aside_failed"),
                        text: format!("{} could not be put back as {name} ({e}): left as it is", off_name(name)),
                    });
                    now.push(name.clone());
                }
            }
        }
        return (now, said, moved);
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
                moved.push((dll.clone(), off.clone()));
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
    (now, said, moved)
}

/// The renames [`set_aside_moving`] made (`moved`) taken back, the last first: for when what was set aside could not be
/// recorded, so no copy of the player's is left aside with nothing to say where it is. What to say of one that could
/// not be.
pub fn undo(moved: &[(PathBuf, PathBuf)]) -> Vec<Said> {
    let mut said = Vec::new();
    for (from, to) in moved.iter().rev() {
        if let Err(e) = std::fs::rename(to, from) {
            said.push(Said {
                code: Some("optiscaler_aside_failed"),
                text: format!("{} could not be renamed back to {} ({e})", to.display(), from.display()),
            });
        }
    }
    said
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

/// A stand-in DLL whose version resource's `key` is `value` (tests: [`says_optiscaler`] reads it as a real one).
#[cfg(test)]
pub(crate) fn stand_in_dll(key: &str, value: &str) -> Vec<u8> {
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

#[cfg(test)]
mod tests {
    use super::*;

    fn dll(key: &str, value: &str) -> Vec<u8> {
        stand_in_dll(key, value)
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

    /// OptiScaler v0.9.5's `[FrameGen]` and `[Menu]` as its OptiScaler.ini has them (comments and most lines left out),
    /// between other sections.
    const SHIPPED: &str = "[FrameGen]\n; nofg, dlssg, nukems ...\nEnabled=auto\nFGInput=auto\nFGOutput=auto\nFTInput=auto\n\n\
                           [Libraries]\nNukemsFgLibrary=auto\n\n[Menu]\n; Shortcut key for opening menu\n; -1 -> No \
                           shortcut key\nShortcutKey=auto\n\nExtendedLimits=auto\n; Shortcut key for FPS overlay\n\
                           FpsShortcutKey=auto\nFpsCycleShortcutKey=auto\nFGShortcutKey=auto\n\n[Spoofing]\n\
                           ShortcutKey=0x2D\nEnabled=true\n";

    #[test]
    fn the_settings_placed_open_its_menu_on_f5_and_keep_its_frame_generation_off() {
        let got = settle(SHIPPED);
        let want = SHIPPED
            .replace("Enabled=auto\nFGInput=auto\nFGOutput=auto", "Enabled=false\nFGInput=nofg\nFGOutput=nofg")
            .replace("ShortcutKey=auto\n\nExtended", "ShortcutKey=0x74\n\nExtended")
            .replace("FpsShortcutKey=auto", "FpsShortcutKey=-1")
            .replace("FpsCycleShortcutKey=auto", "FpsCycleShortcutKey=-1")
            .replace("FGShortcutKey=auto", "FGShortcutKey=-1");
        assert_eq!(got, want, "comments, other lines and other sections' ShortcutKey and Enabled kept");
        assert_eq!(settle(&got), got, "again: the same");
        for (_, _, rule) in LINES {
            if let Rule::Key(default) = rule {
                assert!(!LONGSHOT_KEYS.contains(&default), "{default:#x}");
            }
        }
    }

    #[test]
    fn a_player_s_menu_key_is_kept_but_never_longshot_s_and_frame_generation_never_comes_back() {
        let ini = |menu: &str, fg: &str, fps: &str, on: &str, input: &str| {
            format!(
                "[Menu]\r\nShortcutKey={menu}\r\nFGShortcutKey={fg}\r\nFpsShortcutKey={fps}\r\nFpsCycleShortcutKey=-1\r\n\
                 [FrameGen]\r\nEnabled={on}\r\nFGInput={input}\r\nFGOutput=nofg\r\n"
            )
        };
        let settled = |menu: &str, fps: &str| ini(menu, "-1", fps, "false", "nofg");
        // (the game's Controls row: F2 or Pause, as hex or decimal, kept byte for byte; -1, none, kept; an FPS key of
        // the player's that is not Longshot's kept)
        for (menu, fps) in [("0x71", "-1"), ("113", "-1"), ("-1", "-1"), ("0x13", "0x77")] {
            assert_eq!(settle(&settled(menu, fps)), settled(menu, fps), "{menu} {fps}");
        }
        // (Insert, Home, End, Page Up and Page Down, F10, F11; auto; nothing; another word: their defaults)
        for (menu, fps) in [("0x2D", "0x21"), ("auto", "0x22"), ("F7", "0x23"), ("0", "45"), ("0x79", "0x7A")] {
            assert_eq!(settle(&settled(menu, fps)), settled("0x74", "-1"), "{menu} {fps}");
        }
        // (frame generation: its key, any, and its lines, whatever OptiScaler's menu or the player saved, back off)
        for (fg, on, input) in [("0x75", "true", "nukems"), ("0x13", "auto", "dlssg"), ("auto", "TRUE", "fsrfg")] {
            assert_eq!(settle(&ini("0x74", fg, "-1", on, input)), settled("0x74", "-1"), "{fg} {on} {input}");
        }
        assert_eq!(
            settle(&ini("0x74", "-1", "-1", "False", "NoFG")),
            ini("0x74", "-1", "-1", "False", "NoFG"),
            "any case"
        );
    }

    #[test]
    fn lines_missing_are_put_in_their_sections_and_a_section_missing_is_added() {
        assert_eq!(
            settle("[Menu]\r\nFpsShortcutKey=auto\r\n[Log]\r\nLogLevel=2"),
            "[Menu]\r\nShortcutKey=0x74\r\nFGShortcutKey=-1\r\nFpsCycleShortcutKey=-1\r\nFpsShortcutKey=-1\r\n\
             [Log]\r\nLogLevel=2\r\n[FrameGen]\r\nEnabled=false\r\nFGInput=nofg\r\nFGOutput=nofg\r\n"
        );
        assert_eq!(
            settle("[frameGen]\nFGOutput=nukems\n[Log]\nLogLevel=2"),
            "[frameGen]\nEnabled=false\nFGInput=nofg\nFGOutput=nofg\n[Log]\nLogLevel=2\n[Menu]\nShortcutKey=0x74\n\
             FGShortcutKey=-1\nFpsShortcutKey=-1\nFpsCycleShortcutKey=-1\n",
            "a section's name in any case"
        );
        assert_eq!(settle("[Menu]").lines().count(), 9, "a header with no line end");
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
        assert!(written.starts_with(b"\xEF\xBB\xBF[FrameGen]"), "its byte order mark kept");
        assert!(String::from_utf8_lossy(&written).contains("\nShortcutKey=0x74\n"));
        assert_eq!(apply(&d), Ok(false), "settled: not written again");
        std::fs::write(&ini, b"[Menu]\nShortcutKey=\xff\n").unwrap();
        assert!(apply(&d).is_err(), "not UTF-8: left alone");
        assert_eq!(std::fs::read(&ini).unwrap(), b"[Menu]\nShortcutKey=\xff\n");
        let _ = std::fs::remove_dir_all(&d);
    }
}
