//! The game as the owner of `longshot_options.ini` and of the settings the native sides read (#2434 step d).
//!
//! With [`api::settings::AREA_SETTINGS_LIVE`] on, the settings service's options lines are [`DocOptions`]: the whole
//! file as one [`OptionsDoc`], read at `game_init` (its old versions moved, [`options_store::migrate`]) and written
//! again a moment after a change, by the game alone. Each change of a line rebuilds the snapshot ([`LsSettings`]) from
//! the area mods' values in the document and hands it on:
//!
//! - to the renderer, `settings_link::apply(now, at_start)`, the start's snapshot kept for what applies at the next
//!   start;
//! - to the host, [`game_settings`]: the latest snapshot behind an atomic pointer, the ones before it kept alive for
//!   [`KEPT`] more changes, so a reader on another thread that read the pointer just before a change still reads a
//!   whole snapshot.
//!
//! With the switch off the renderer still owns the file ([`crate::options::IniOptions`]) and [`game_settings`] answers
//! NULL: the host reads the renderer's rows as before (`host/game_settings.h`).

use std::collections::VecDeque;
use std::path::PathBuf;
use std::sync::atomic::{AtomicBool, AtomicPtr, AtomicU64, Ordering};
use std::sync::{Arc, Mutex, MutexGuard, OnceLock, PoisonError};
use std::time::Duration;

use api::settings::{OptionsFile, SettingDecl};
use host_sys::settings_abi::LsSettings;

use crate::options_store::{self, OPTIONS_VERSION, OptionsDoc};

/// How many snapshots before the latest stay allocated.
const KEPT: usize = 2;
/// How long after a change the file is written: a slider dragged writes once.
const WRITE_AFTER: Duration = Duration::from_millis(500);

/// The options file as the game owns it.
pub struct DocOptions {
    doc: Mutex<OptionsDoc>,
    /// Where it is written; `None` (no profile chosen) keeps it in memory.
    path: Option<PathBuf>,
    /// The area mods' declarations, read once.
    decls: Vec<SettingDecl>,
    /// A write is owed.
    dirty: AtomicBool,
    generation: AtomicU64,
}

impl DocOptions {
    /// The file at `path` read (none or unreadable: an empty one), its old versions moved as the renderer moved them
    /// (`aspect`: the shape the host started the picture at), and its values held to their declarations.
    #[must_use]
    pub fn open(path: Option<PathBuf>, decls: Vec<SettingDecl>, aspect: Option<f32>) -> Self {
        let text = path.as_ref().and_then(|p| std::fs::read_to_string(p).ok()).unwrap_or_default();
        let mut doc = OptionsDoc::parse(&text);
        let mut values = options_store::read_values(&doc, &decls);
        let had = doc.has_options();
        options_store::migrate(&doc, &mut values, aspect);
        options_store::write_values(&mut doc, &decls, &values);
        let moved = doc.value_text("options_version").map(options_store::atoi) != Some(OPTIONS_VERSION);
        if had && moved {
            doc.set("options_version", &OPTIONS_VERSION.to_string());
        }
        let me =
            Self { doc: Mutex::new(doc), path, decls, dirty: AtomicBool::new(false), generation: AtomicU64::new(0) };
        if had && moved {
            me.dirty.store(true, Ordering::Release);
        }
        me
    }

    fn doc(&self) -> MutexGuard<'_, OptionsDoc> {
        self.doc.lock().unwrap_or_else(PoisonError::into_inner)
    }

    /// The snapshot of the document's values now, its generation moved on.
    #[must_use]
    pub fn snapshot(&self) -> LsSettings {
        let values = options_store::read_values(&self.doc(), &self.decls);
        options_store::snapshot(&values, self.generation.fetch_add(1, Ordering::Relaxed).wrapping_add(1))
    }

    /// The file's text as it would be written now.
    #[must_use]
    pub fn text(&self) -> String {
        self.doc().render()
    }

    /// Writes the file when a write is owed (a temporary file beside it, then renamed over it). False: not written.
    pub fn flush(&self) -> bool {
        if !self.dirty.swap(false, Ordering::AcqRel) {
            return false;
        }
        let Some(path) = &self.path else { return false };
        let text = self.text();
        let part = path.with_extension("ini.part");
        let done = std::fs::write(&part, text.as_bytes()).and_then(|()| std::fs::rename(&part, path));
        if let Err(e) = done {
            host_sys::log::warn(&format!("game: the options file {} not written: {e}", path.display()));
            self.dirty.store(true, Ordering::Release);
            return false;
        }
        true
    }

    fn changed(&self) {
        self.dirty.store(true, Ordering::Release);
        publish(self.snapshot());
        writer_wake();
    }
}

impl OptionsFile for DocOptions {
    fn line(&self, key: &str) -> Option<String> {
        self.doc().value_text(key).map(str::to_owned)
    }

    fn set_line(&self, key: &str, text: &str) {
        let changed = {
            let mut doc = self.doc();
            let changed = doc.value_text(key) != Some(text);
            if changed {
                doc.set(key, text);
            }
            changed
        };
        if changed {
            self.changed();
        }
    }
}

/// The game's options file for the run, once [`open`] made it.
static DOC: OnceLock<Arc<DocOptions>> = OnceLock::new();

/// Opens the options file as the game's own and hands its first snapshot to the renderer and the host. Once, at
/// `game_init`, before the settings service starts; later calls give the same.
pub fn open() -> Arc<DocOptions> {
    Arc::clone(DOC.get_or_init(|| {
        let doc = DocOptions::open(host_sys::paths::options_file(), options_store::area_decls(), None);
        publish(doc.snapshot());
        if doc.dirty.load(Ordering::Acquire) {
            doc.flush();
        }
        Arc::new(doc)
    }))
}

/// The game's options file, `None` while the renderer still owns it.
#[must_use]
pub fn opened() -> Option<Arc<DocOptions>> {
    DOC.get().cloned()
}

/// Writes the options file now if a write is owed (`game_shutdown`).
pub fn flush() {
    if let Some(doc) = DOC.get() {
        doc.flush();
    }
}

static WAKE: (Mutex<bool>, std::sync::Condvar) = (Mutex::new(false), std::sync::Condvar::new());

/// Starts the writer (once) and tells it a write is owed: it waits [`WRITE_AFTER`] from the last change, then writes.
fn writer_wake() {
    static STARTED: OnceLock<()> = OnceLock::new();
    STARTED.get_or_init(|| {
        let spawned = std::thread::Builder::new().name("ls-options".into()).spawn(|| {
            let (lock, cv) = &WAKE;
            loop {
                let mut owed = lock.lock().unwrap_or_else(PoisonError::into_inner);
                while !*owed {
                    owed = cv.wait(owed).unwrap_or_else(PoisonError::into_inner);
                }
                // (a later change in the wait moves the write on)
                loop {
                    *owed = false;
                    let (g, t) = cv.wait_timeout(owed, WRITE_AFTER).unwrap_or_else(PoisonError::into_inner);
                    owed = g;
                    if t.timed_out() && !*owed {
                        break;
                    }
                }
                drop(owed);
                flush();
            }
        });
        if let Err(e) = spawned {
            host_sys::log::warn(&format!("game: the options file's writer did not start ({e}): written at the end"));
        }
    });
    let (lock, cv) = &WAKE;
    *lock.lock().unwrap_or_else(PoisonError::into_inner) = true;
    cv.notify_one();
}

static NOW: AtomicPtr<LsSettings> = AtomicPtr::new(core::ptr::null_mut());
static RING: Mutex<VecDeque<Box<LsSettings>>> = Mutex::new(VecDeque::new());
static AT_START: OnceLock<LsSettings> = OnceLock::new();

/// `now` made the latest snapshot: the host's [`game_settings`] and the renderer's (with the start's).
pub fn publish(now: LsSettings) {
    let at_start = AT_START.get_or_init(|| now.clone());
    if !host_sys::settings_link::apply(&now, at_start) {
        host_sys::log::info("game: the renderer did not take the settings snapshot (none, or before version 71)");
    }
    let held = Box::new(now);
    let mut ring = RING.lock().unwrap_or_else(PoisonError::into_inner);
    NOW.store(core::ptr::from_ref::<LsSettings>(&held).cast_mut(), Ordering::Release);
    ring.push_back(held);
    while ring.len() > KEPT + 1 {
        ring.pop_front();
    }
}

/// The game's settings as the host reads them: the latest snapshot, NULL while the renderer still owns them
/// ([`api::settings::AREA_SETTINGS_LIVE`] off). The snapshot stays valid until [`KEPT`] more changes: read a field
/// per use, never keep the pointer. Any thread.
#[unsafe(no_mangle)]
pub extern "C" fn game_settings() -> *const LsSettings {
    NOW.load(Ordering::Acquire).cast_const()
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn a_file_with_no_change_is_not_written_and_keeps_its_bytes() {
        let doc = DocOptions::open(None, Vec::new(), None);
        assert!(!doc.flush());
        assert_eq!(doc.text(), "");
    }

    #[test]
    fn a_line_set_is_read_back_and_owes_a_write() {
        let doc = DocOptions::open(None, Vec::new(), None);
        doc.set_line("walk_speed", "50");
        assert_eq!(doc.line("walk_speed").as_deref(), Some("50"));
        assert!(doc.dirty.load(Ordering::Acquire));
        assert!(!game_settings().is_null(), "a change publishes a snapshot");
    }

    #[test]
    fn the_snapshots_generation_moves_on() {
        let doc = DocOptions::open(None, Vec::new(), None);
        let a = doc.snapshot().generation;
        assert!(doc.snapshot().generation > a);
    }
}
