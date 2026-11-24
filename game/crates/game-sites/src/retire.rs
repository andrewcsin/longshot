//! What was replaced while hooks may still read it: kept until its readers have been seen at zero, then let go.
//!
//! A rule's table and a site's chain are each published whole, by one atomic swap of a pointer. A hook that loaded
//! the old pointer just before the swap finishes with the old one, so the old one cannot be freed at once. Each is
//! counted by readers instead: a hook counts itself in (sequentially consistent) before it loads the pointer and out
//! after it is done. Once the count has been seen at zero after the swap, every reader that could have loaded the
//! old pointer has left, and every later one loads the new pointer: the old one can go
//! (docs/dev/reference/hooks.md#inline-data-rules has the argument).
//!
//! There is no point in the frame where no game thread can be in a hook, so this never waits: each
//! [`reclaim`] lets go of what is free and keeps the rest for the next one, which the acquire phase runs.

use std::sync::atomic::{AtomicBool, AtomicU32, Ordering};
use std::sync::{Arc, Mutex};

use crate::phase::{self, Phase};

/// What is let go once its readers are seen at zero.
pub(crate) enum Gone {
    /// Something the game side owns (a chain, a Rust table): dropped.
    Owned(Box<dyn Send>),
    /// A table the host's C allocated (published through `hos_table_publish`): freed with the host's `free`.
    Host(*mut core::ffi::c_void),
}

// SAFETY: a host table's pointer is only ever passed to the host's free, once, from whichever thread reclaims.
unsafe impl Send for Gone {}

struct Retired {
    gone: Gone,
    readers: &'static AtomicU32,
    then: Option<Box<dyn FnOnce() + Send>>,
}

static RETIRED: Mutex<Vec<Retired>> = Mutex::new(Vec::new());
static PHASE_ADDED: AtomicBool = AtomicBool::new(false);
/// Retired things waiting, past which the log says a reader has not left (once a run).
const RETIRED_SAY: usize = 1024;

/// Keeps `gone` until `readers` has been seen at zero, then lets it go and calls `then`.
pub(crate) fn retire(gone: Gone, readers: &'static AtomicU32, then: Option<Box<dyn FnOnce() + Send>>) {
    let waiting = {
        let mut list = RETIRED.lock().unwrap_or_else(std::sync::PoisonError::into_inner);
        list.push(Retired { gone, readers, then });
        list.len()
    };
    // (nothing retired can be let go while a reader stays in, so a reader that never leaves keeps every table published
    // after it: said once, as that is a bug of the reader's, never freed under it)
    static SAID: AtomicBool = AtomicBool::new(false);
    if waiting >= RETIRED_SAY && !SAID.swap(true, Ordering::Relaxed) {
        host_sys::log::info(&format!(
            "sites: {waiting} retired tables wait for their readers: a reader has not left its table (they are kept)"
        ));
    }
    // (the first retirement adds the reclaim to the acquire phase, at order 20 of the engine's 0..99; with nothing
    // ever retired, nothing is added and the phase costs what it did)
    if !PHASE_ADDED.swap(true, Ordering::AcqRel) {
        phase::add(Phase::Acquire, 20, Arc::new(|_, _| reclaim()));
    }
}

/// Lets go of what was retired and whose readers are seen at zero now; keeps the rest. Any thread, any time.
pub fn reclaim() {
    let free: Vec<Retired> = {
        let mut list = RETIRED.lock().unwrap_or_else(std::sync::PoisonError::into_inner);
        if list.is_empty() {
            return;
        }
        // (seq_cst, as the readers' count-in and the publisher's swap, which the lock orders before this)
        let (go, keep): (Vec<_>, Vec<_>) = list.drain(..).partition(|r| r.readers.load(Ordering::SeqCst) == 0);
        *list = keep;
        go
    };
    // (outside the lock: a `then` may remove or publish again, which retires more)
    for r in free {
        match r.gone {
            Gone::Owned(b) => drop(b),
            Gone::Host(p) => {
                // SAFETY: a table the host allocated and handed over with hos_table_publish, freed once, here.
                unsafe { host_sys::mem::free_host(p) };
            }
        }
        if let Some(then) = r.then {
            then();
        }
    }
}

/// How many retired things wait for their readers (tests and the inspector).
#[must_use]
pub fn waiting() -> usize {
    RETIRED.lock().unwrap_or_else(std::sync::PoisonError::into_inner).len()
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::sync::atomic::AtomicUsize;

    #[test]
    fn kept_while_read_then_let_go() {
        static READERS: AtomicU32 = AtomicU32::new(1);
        static DONE: AtomicUsize = AtomicUsize::new(0);
        retire(
            Gone::Owned(Box::new(7u32)),
            &READERS,
            Some(Box::new(|| {
                DONE.fetch_add(1, Ordering::SeqCst);
            })),
        );
        reclaim();
        assert_eq!(DONE.load(Ordering::SeqCst), 0, "a reader is still in");
        READERS.store(0, Ordering::SeqCst);
        reclaim();
        assert_eq!(DONE.load(Ordering::SeqCst), 1);
        reclaim();
        assert_eq!(DONE.load(Ordering::SeqCst), 1, "let go once");
    }
}
