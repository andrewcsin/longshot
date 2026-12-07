//! Whether a piece's code is the game's own: no ExeFS patch of the build writes a byte of it (the README's "Patched
//! code runs translated"). A piece names the spans of guest code it stands in for (the routine, and every routine its
//! kernel does not call back through the game); [`Stock::is_stock`] asks the host once, on the piece's first call
//! (the build's ranges are published at the game's start, before the first guest instruction), and keeps the answer,
//! so a call pays one load.

use std::sync::atomic::{AtomicU8, Ordering::Relaxed};

const UNASKED: u8 = 0;
const STOCK: u8 = 1;
const NOT_STOCK: u8 = 2;

/// A piece's code spans, (address, length) each, and whether they are stock, once asked.
#[derive(Debug)]
pub struct Stock {
    spans: &'static [(u64, u64)],
    state: AtomicU8,
}

impl Stock {
    /// The piece's code: the spans its kernel stands in for.
    #[must_use]
    pub const fn new(spans: &'static [(u64, u64)]) -> Self {
        Self { spans, state: AtomicU8::new(UNASKED) }
    }

    /// Whether no patch of the build writes the piece's code (`host_sys::info::exefs_overlaps` is `Some(false)`).
    /// Patched or unknown (an older build without `exefs_ranges.txt`, a span that wraps): `false`, and the call runs
    /// translated. Two threads asking first both ask the host and store the same answer.
    #[must_use]
    pub fn is_stock(&self) -> bool {
        match self.state.load(Relaxed) {
            STOCK => true,
            NOT_STOCK => false,
            _ => {
                let stock = host_sys::info::exefs_overlaps(self.spans) == Some(false);
                self.state.store(if stock { STOCK } else { NOT_STOCK }, Relaxed);
                stock
            }
        }
    }

    /// The spans it was given.
    #[must_use]
    pub const fn spans(&self) -> &'static [(u64, u64)] {
        self.spans
    }

    /// Forget the answer, so the next call asks again: for tests, which publish other ranges between cases.
    pub fn forget(&self) {
        self.state.store(UNASKED, Relaxed);
    }
}
