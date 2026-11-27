//! `longshot_options.ini` as the game side keeps its lines (`api::settings::OptionsFile`): the renderer owns the file
//! and its reader and writer; the game's lines go through `game.h`.
//!
//! - At the start the renderer's reader hands over every line whose key it does not own (`game_options_load`): the
//!   game's settings kept in the file (`Store::Options`), and the system mods' switches from before they were mods.
//! - The settings service reads and sets lines here ([`OptionsFile`]); a set asks the renderer to write the file again
//!   (`host_sys::options::changed`).
//! - The renderer's writer asks for the game's lines back (`game_options_key` by index, `game_options_value` by key):
//!   the lines the game side read or set this run. It skips those keys among the lines it keeps of the file
//!   (`game_options_has`), so no key is written twice; a line the game never looked at (a mod's not loaded this run)
//!   stays among the renderer's kept lines, as it is.
//!
//! Any thread: the menu's thread sets settings too, so the lines are under a lock.
//!
//! Once the game owns the file (#2434 step d, `crate::settings_now`), the same four calls are the renderer's way to
//! it: `game_options_key` and `game_options_value` list the whole file's lines for its reader (`menu_init`), and
//! `game_options_load` takes each line its writer makes ([`crate::settings_now::DocOptions::from_renderer`]).

use core::ffi::{CStr, c_char};
use std::collections::{BTreeMap, BTreeSet};
use std::ffi::CString;
use std::sync::{Arc, Mutex, MutexGuard, OnceLock, PoisonError};

use api::settings::OptionsFile;

/// The game's lines of the options file.
#[derive(Debug, Default)]
pub struct IniOptions {
    lines: Mutex<BTreeMap<String, String>>,
    /// The keys the game side read or set: the lines it writes back.
    used: Mutex<BTreeSet<String>>,
    /// The keys as the renderer's writer last listed them (`game_options_key` hands out pointers into it).
    listed: Mutex<Vec<CString>>,
}

impl IniOptions {
    fn lines(&self) -> MutexGuard<'_, BTreeMap<String, String>> {
        self.lines.lock().unwrap_or_else(PoisonError::into_inner)
    }

    fn used(&self) -> MutexGuard<'_, BTreeSet<String>> {
        self.used.lock().unwrap_or_else(PoisonError::into_inner)
    }

    /// A line as the file holds it, from the renderer's reader (no write asked; the line's end dropped).
    pub fn load(&self, key: &str, text: &str) {
        self.lines().insert(key.to_owned(), text.trim_end_matches(['\r', '\n']).to_owned());
    }

    /// The keys the game side writes back, in order: those it read or set that have a line.
    #[must_use]
    pub fn keys(&self) -> Vec<String> {
        let used: Vec<String> = self.used().iter().cloned().collect();
        let lines = self.lines();
        used.into_iter().filter(|k| lines.contains_key(k)).collect()
    }

    /// Whether the game side writes `key` back.
    #[must_use]
    pub fn has(&self, key: &str) -> bool {
        // (one lock at a time: `keys` takes the two in the other order)
        let used = self.used().contains(key);
        used && self.lines().contains_key(key)
    }
}

impl OptionsFile for IniOptions {
    fn line(&self, key: &str) -> Option<String> {
        self.used().insert(key.to_owned());
        self.lines().get(key).cloned()
    }

    fn set_line(&self, key: &str, text: &str) {
        self.used().insert(key.to_owned());
        let changed = self.lines().insert(key.to_owned(), text.to_owned()).as_deref() != Some(text);
        if changed {
            host_sys::options::changed();
        }
    }
}

/// The lines of an options file's text, as the renderer's reader splits them: a key, then `=` and its text; a line
/// without `=` left out.
pub fn lines_of(text: &str) -> impl Iterator<Item = (&str, &str)> {
    text.lines().filter_map(|l| l.split_once('='))
}

/// The options file read once at `game_init`, before the renderer starts and hands its lines over (`game_options_load`
/// gives them again, the same), so the settings kept there have their lines from the start. Nothing when the file
/// cannot be read.
pub fn preload(path: &std::path::Path) {
    let Ok(text) = std::fs::read_to_string(path) else { return };
    let o = options();
    for (key, value) in lines_of(&text) {
        o.load(key, value);
    }
}

/// The game's options lines, one for the run.
pub fn options() -> Arc<IniOptions> {
    static OPTIONS: OnceLock<Arc<IniOptions>> = OnceLock::new();
    Arc::clone(OPTIONS.get_or_init(|| Arc::new(IniOptions::default())))
}

/// Text the C handed over; `None` for null or text that is not UTF-8.
///
/// # Safety
///
/// `p` is null or NUL-terminated, valid for the call.
pub(crate) unsafe fn c_str<'a>(p: *const c_char) -> Option<&'a str> {
    if p.is_null() {
        return None;
    }
    // SAFETY: the caller's contract.
    unsafe { CStr::from_ptr(p) }.to_str().ok()
}

/// `text` into the caller's buffer of `cap` bytes, cut at a character boundary to fit, always NUL-ended (cap > 0).
///
/// # Safety
///
/// `out` is null or writable for `cap` bytes.
pub(crate) unsafe fn put_text(text: &str, out: *mut c_char, cap: usize) {
    if out.is_null() || cap == 0 {
        return;
    }
    let mut n = text.len().min(cap - 1);
    while !text.is_char_boundary(n) {
        n -= 1;
    }
    let b = &text.as_bytes()[..n];
    let n = b.iter().position(|&c| c == 0).unwrap_or(n);
    // SAFETY: the caller's contract: cap bytes, and n + 1 <= cap.
    unsafe {
        core::ptr::copy_nonoverlapping(b.as_ptr(), out.cast::<u8>(), n);
        *out.add(n) = 0;
    }
}

/// A line of the options file the renderer's reader does not own: its key and its text as the file holds them. Any
/// thread; may come before `game_init`.
///
/// # Safety
///
/// `key` and `value` null or NUL-terminated.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn game_options_load(key: *const c_char, value: *const c_char) {
    // SAFETY: the caller's contract.
    let (Some(key), value) = (unsafe { c_str(key) }, unsafe { c_str(value) }) else { return };
    if key.is_empty() {
        return;
    }
    if let Some(doc) = crate::settings_now::opened() {
        doc.from_renderer(key, value.unwrap_or(""));
        return;
    }
    options().load(key, value.unwrap_or(""));
}

/// The game's key at index `i` for the renderer's writer, NULL past the last. Index 0 takes a new list (the pointers of
/// the one before stay valid until the next index 0).
#[unsafe(no_mangle)]
pub extern "C" fn game_options_key(i: core::ffi::c_int) -> *const c_char {
    if let Some(doc) = early_doc() {
        return usize::try_from(i).map_or(core::ptr::null(), |i| crate::settings_now::listed_key(&doc, i));
    }
    let o = options();
    let mut listed = o.listed.lock().unwrap_or_else(PoisonError::into_inner);
    if i == 0 {
        *listed = o.keys().into_iter().filter_map(|k| CString::new(k).ok()).collect();
    }
    usize::try_from(i).ok().and_then(|i| listed.get(i)).map_or(core::ptr::null(), |k| k.as_ptr())
}

/// Whether the game side writes the line of `key` back (1): the renderer's writer leaves it out of the lines it keeps.
///
/// # Safety
///
/// `key` null or NUL-terminated.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn game_options_has(key: *const c_char) -> core::ffi::c_int {
    // SAFETY: the caller's contract.
    let Some(k) = (unsafe { c_str(key) }) else { return 0 };
    if let Some(doc) = early_doc() {
        return core::ffi::c_int::from(doc.line(k).is_some());
    }
    core::ffi::c_int::from(options().has(k))
}

/// A game key's text to write (`""` for no such line), into `out` of `cap` bytes.
///
/// # Safety
///
/// `key` null or NUL-terminated; `out` writable for `cap` bytes.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn game_options_value(key: *const c_char, out: *mut c_char, cap: usize) {
    // SAFETY: the caller's contract.
    let text = unsafe { c_str(key) }
        .and_then(|k| match early_doc() {
            // (the file's line, the player's: never the environment's value over it, which the snapshot carries)
            Some(doc) => doc.file_line(k),
            None => options().line(k),
        })
        .unwrap_or_default();
    // SAFETY: the caller's contract.
    unsafe { put_text(&text, out, cap) };
}

/// A setting's line as the run has it, the run's layer over the file's (`--set`, `LONGSHOT_SET`: what the host's C
/// reads, never writes back), into `out` of `cap` bytes: 1 when there is one, 0 (and `""`) when not.
///
/// # Safety
///
/// `key` null or NUL-terminated; `out` writable for `cap` bytes.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn game_setting_line(key: *const c_char, out: *mut c_char, cap: usize) -> core::ffi::c_int {
    // SAFETY: the caller's contract.
    let text = unsafe { c_str(key) }.and_then(|k| match early_doc() {
        Some(doc) => doc.line(k),
        None => options().line(k),
    });
    // SAFETY: the caller's contract.
    unsafe { put_text(text.as_deref().unwrap_or_default(), out, cap) };
    core::ffi::c_int::from(text.is_some())
}

/// Whether the run sets `key`'s line over the file (`--set`, `--settings`, `LONGSHOT_SET`): 1 when it does.
///
/// # Safety
///
/// `key` null or NUL-terminated.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn game_setting_by_run(key: *const c_char) -> core::ffi::c_int {
    // SAFETY: the caller's contract.
    let Some(k) = (unsafe { c_str(key) }) else { return 0 };
    core::ffi::c_int::from(early_doc().is_some_and(|d| d.set_by_run(k)))
}

/// The game's settings for a reader that may come before `game_init` (the host's C at its start, the renderer):
/// opened now when they are not yet.
pub(crate) fn early_doc() -> Option<std::sync::Arc<crate::settings_now::DocOptions>> {
    crate::settings_now::opened().or_else(|| api::settings::AREA_SETTINGS_LIVE.then(crate::settings_now::open))
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn only_the_lines_the_game_used_are_written_back() {
        let o = IniOptions::default();
        o.load("sprint", "1\r\n");
        o.load("resolution", "3");
        o.load("discord_status", "0");
        o.set_line("walk_speed", "50");
        assert_eq!(o.line("sprint").as_deref(), Some("1"));
        assert_eq!(o.line("unknown"), None);
        assert_eq!(o.keys(), ["sprint", "walk_speed"], "the renderer's own lines and unread ones stay its");
        assert!(o.has("sprint") && !o.has("resolution") && !o.has("unknown"));
    }

    #[test]
    fn the_files_lines_are_split_at_their_first_equals_sign() {
        let got: Vec<(&str, &str)> = lines_of("a=1\nno line\nb=x=y\r\n").collect();
        assert_eq!(got, [("a", "1"), ("b", "x=y")]);
    }

    #[test]
    fn text_is_cut_on_a_character_boundary() {
        let mut buf = [0x55 as c_char; 4];
        // SAFETY: test: a 4-byte buffer.
        unsafe { put_text("aé€", buf.as_mut_ptr(), buf.len()) };
        // ("a" + "é" is 3 bytes; "€" would not fit with the NUL)
        // SAFETY: test: NUL-ended above.
        assert_eq!(unsafe { CStr::from_ptr(buf.as_ptr()) }.to_str().unwrap(), "aé");
    }
}
