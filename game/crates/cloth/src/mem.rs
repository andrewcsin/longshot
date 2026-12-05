//! Guest memory as the kernels take it: `native_hook::mem` (host pointers of whole guest ranges, checked once a call),
//! by the names the hooks use, and the cloth's own records of particle slots.

pub(crate) use native_hook::mem::{Span, host, mark, overlaps, span, top_u16, u16_span};

use native_hook::mem::record_u16s;

/// The offsets of the 16 u16 indices of a collision batch.
pub(crate) const BATCH_AT: [u64; 16] = [0, 2, 4, 6, 8, 10, 12, 14, 16, 18, 20, 22, 24, 26, 28, 30];

/// Records naming particle slots: `n` of `size` bytes in `p`, each slot a u16 at the offsets `at`.
pub(crate) struct Records<'a> {
    pub p: Span,
    pub n: u64,
    pub size: u64,
    pub at: &'a [u64],
}

impl Records<'_> {
    /// The highest slot they name (0 for none).
    pub fn top(&self) -> u32 {
        top_u16(self.p, self.n, self.size, self.at)
    }

    /// Every slot they name, record by record (checked once, as [`record_u16s`]).
    pub fn slots(&self) -> impl Iterator<Item = u32> + '_ {
        record_u16s(self.p, 0, self.n, self.size, self.at)
    }
}
