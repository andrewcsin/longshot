/// The box-against-view test's entry, for running the lift in check mode.
pub(crate) const BOX_TEST: u64 = 0x8002_9240;

pub(crate) const VOLUME_ARG: usize = 0;
pub(crate) const BOX_ARG: usize = 1;
pub(crate) const VISIBLE_RESULT: usize = 0;

/// Callers keep values in v16 through v19 across this leaf. Check mode compares both halves.
pub(crate) const CARRIED_VECTORS: u32 = 0b1111 << 16;

pub(crate) const PLANE_COUNT: usize = 0xe0;
pub(crate) const INLINE_PLANES: i32 = 6;
pub(crate) const VOLUME_BYTES: u64 = 0xe8;
pub(crate) const FIRST_PLANE_END: u64 = 0x34;
pub(crate) const PLANE_STRIDE: u64 = 0x20;
pub(crate) const BOX_BYTES: u64 = 0x20;
