//! The waits the game tells, from the sites' threads to the input thread.
//!
//! The sites `menu.buttonWait` and `menu.buttonWaitNoDecideAnim` run on the game's threads as each wait begins; the
//! controller read that runs the machine takes what they told. A wait is rare (a few a launch), so a short lock is
//! all it needs. The C kept only the latest wait under a sequence count; this keeps every one since the last read,
//! and the machine looks at the latest, as the C did.

use std::sync::Mutex;

use crate::machine::{PRESS_ON, Wait};

/// The waits told since the last take.
#[derive(Debug, Default)]
pub struct Told {
    waits: Mutex<Vec<Wait>>,
}

impl Told {
    /// Nothing told yet.
    #[must_use]
    pub const fn new() -> Self {
        Self { waits: Mutex::new(Vec::new()) }
    }

    /// A wait begins on `screen` at `now_ms` (a site, any thread). Returns its index in [`PRESS_ON`], for the log.
    pub fn tell(&self, screen: &str, now_ms: i64) -> Option<usize> {
        let which = PRESS_ON.iter().position(|s| *s == screen);
        self.waits
            .lock()
            .unwrap_or_else(std::sync::PoisonError::into_inner)
            .push(Wait { screen: which, begun_ms: now_ms });
        which
    }

    /// The waits told since the last take, oldest first (the input thread).
    pub fn take(&self) -> Vec<Wait> {
        std::mem::take(&mut *self.waits.lock().unwrap_or_else(std::sync::PoisonError::into_inner))
    }
}
