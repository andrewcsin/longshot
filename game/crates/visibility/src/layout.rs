/// The box-against-view test's entry in build e0f3ccfa, for running the lift in check mode. A harness that places
/// the site in another build must check that the site resolved to this address first.
pub(crate) const BOX_TEST: u64 = 0x8002_9240;

pub(crate) const VOLUME_ARG: usize = 0;
pub(crate) const BOX_ARG: usize = 1;
pub(crate) const VISIBLE_RESULT: usize = 0;

/// Callers keep values in v16 through v19 across this leaf. Check mode compares both halves.
pub(crate) const CARRIED_VECTORS: u32 = 0b1111 << 16;

/// One corner of a box, four floats: the volume's `Vmin` at its start and `Vmax` after it; the model's `Bmin`, then
/// `Bmax`.
pub(crate) const CORNER_BYTES: usize = 0x10;
pub(crate) const FIRST_PLANE: u64 = 0x20;
pub(crate) const FIRST_PLANE_END: u64 = 0x34;
pub(crate) const PLANE_STRIDE: u64 = 0x20;
pub(crate) const PLANE_COUNT: usize = 0xe0;
/// Nonzero when the volume's box is tested.
pub(crate) const BOX_WORD: usize = 0xe4;
pub(crate) const VOLUME_BYTES: u64 = 0xe8;
pub(crate) const BOX_BYTES: u64 = 0x20;

/// The most planes the hook takes. A call with more runs lifted from the plane past this one.
pub(crate) const MAX_PLANES: u64 = 64;
