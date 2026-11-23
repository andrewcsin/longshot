//! A mod's heap counter: every allocation of its interpreter, and of its workers' interpreters, is charged to one
//! counter against one limit (64 MB: [`crate::limits::HEAP_LIMIT`]). What the host keeps for a mod outside its
//! interpreter (a worker's queued messages) is charged to the same counter.
//!
//! The counter is atomic: workers charge it from their own threads.

use std::sync::Arc;
use std::sync::atomic::{AtomicUsize, Ordering};

/// The bytes a mod's runtimes use, and the most they may.
#[derive(Debug)]
pub struct HeapCounter {
    used: AtomicUsize,
    limit: usize,
}

impl HeapCounter {
    /// A counter at zero with `limit` bytes to give.
    #[must_use]
    pub fn new(limit: usize) -> Arc<Self> {
        Arc::new(Self { used: AtomicUsize::new(0), limit })
    }

    /// `n` more bytes charged: `true`, or `false` (nothing charged) when they would pass the limit.
    pub fn charge(&self, n: usize) -> bool {
        if n > usize::MAX / 2 {
            return false;
        }
        let now = self.used.fetch_add(n, Ordering::Relaxed).wrapping_add(n);
        if now >= n && now <= self.limit {
            return true;
        }
        self.used.fetch_sub(n, Ordering::Relaxed);
        false
    }

    /// `n` bytes given back.
    pub fn uncharge(&self, n: usize) {
        self.used.fetch_sub(n, Ordering::Relaxed);
    }

    /// The bytes in use now.
    #[must_use]
    pub fn used(&self) -> usize {
        self.used.load(Ordering::Relaxed)
    }

    /// The most bytes it gives.
    #[must_use]
    pub fn limit(&self) -> usize {
        self.limit
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn a_charge_past_the_limit_is_refused_and_leaves_nothing() {
        let h = HeapCounter::new(100);
        assert!(h.charge(60));
        assert!(!h.charge(41));
        assert_eq!(h.used(), 60);
        assert!(h.charge(40));
        assert_eq!(h.used(), 100);
        h.uncharge(100);
        assert_eq!(h.used(), 0);
        assert!(!h.charge(usize::MAX));
    }
}
