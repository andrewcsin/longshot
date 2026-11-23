//! `longshot_options.ini`, as the game side reads and writes its lines: the settings kept there (`Store::Options`),
//! the system mods' switches and settings from before they were mods (`legacySwitch`, `legacyOption`).
//!
//! The renderer owns the file (its own options are in it too); `longshot-game` implements [`OptionsFile`] over it.
//! Each line is `key=text`; the game side's values are written in these forms, which the renderer's reader takes:
//!
//! | Setting | Text |
//! |---|---|
//! | toggle | `1` or `0` (`true` and `false` read too) |
//! | choice, slider | the whole number |
//! | number | the number, shortest form |
//! | text, colour | the text as it is (a colour `#rrggbb`) |
//! | keybind | `<key>` or `<key>+<pad>`, `+<pad>` for a button alone, empty for none |

use std::collections::BTreeMap;
use std::sync::Mutex;

/// The options file's lines, by key. Any thread (the menu's sets them too).
pub trait OptionsFile: Send + Sync {
    /// The text after `key=`, `None` when the file has no such line.
    fn line(&self, key: &str) -> Option<String>;
    /// The line set (made when missing), and the file written again at the renderer's next write.
    fn set_line(&self, key: &str, text: &str);
}

/// An options file in memory, for tests and for a run with none.
#[derive(Debug, Default)]
pub struct MemOptions {
    lines: Mutex<BTreeMap<String, String>>,
}

impl MemOptions {
    /// A file of these lines.
    #[must_use]
    pub fn with(lines: &[(&str, &str)]) -> Self {
        Self { lines: Mutex::new(lines.iter().map(|(k, v)| ((*k).to_owned(), (*v).to_owned())).collect()) }
    }
}

impl OptionsFile for MemOptions {
    fn line(&self, key: &str) -> Option<String> {
        self.lines.lock().unwrap_or_else(std::sync::PoisonError::into_inner).get(key).cloned()
    }

    fn set_line(&self, key: &str, text: &str) {
        self.lines.lock().unwrap_or_else(std::sync::PoisonError::into_inner).insert(key.to_owned(), text.to_owned());
    }
}

/// A `legacySwitch` line read as a switch: `0`/`false` off, `1`/`true` on, `None` for anything else or no line.
#[must_use]
pub fn switch_line(options: &dyn OptionsFile, key: &str) -> Option<bool> {
    match options.line(key)?.as_str() {
        "0" | "false" => Some(false),
        "1" | "true" => Some(true),
        _ => None,
    }
}
