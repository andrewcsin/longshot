//! Bounded reads and writes of the game's records for the engine port (`game-gfx`), mirroring `game-core::mem`.
//!
//! Every access checks the address (not in the null page below `guest::NULL_PAGE_END`, no wrap past `2^64`, inside the
//! guest window `host_sys::mem::range`) and copies bytes as the C's `memcpy` did, so a torn or unmapped pointer reads
//! as `None` and writes nothing.

use core::marker::PhantomData;

use guest::{GuestPtr, NULL_PAGE_END, read_bytes, write_bytes};

/// A plain number of the game's, read from and written to guest memory as its little-endian bytes.
pub trait Scalar: Copy + Send + Sync + 'static {
    /// Its size in bytes.
    const SIZE: usize;
    /// The value of its little-endian bytes (`b` is exactly [`Self::SIZE`] long).
    fn from_le(b: &[u8]) -> Self;
    /// Its little-endian bytes into `out` (exactly [`Self::SIZE`] long).
    fn to_le(self, out: &mut [u8]);
}

macro_rules! scalars {
    ($($t:ty),*) => {$(
        impl Scalar for $t {
            const SIZE: usize = core::mem::size_of::<$t>();
            fn from_le(b: &[u8]) -> Self {
                let mut a = [0u8; core::mem::size_of::<$t>()];
                a.copy_from_slice(b);
                <$t>::from_le_bytes(a)
            }
            fn to_le(self, out: &mut [u8]) {
                out.copy_from_slice(&self.to_le_bytes());
            }
        }
    )*};
}
scalars!(u8, u16, u32, u64, i8, i16, i32, i64);

/// The guest address of the `len` bytes at `base + off`, when all of them may be touched: `None` when the sum wraps,
/// lies in the null page, or leaves the guest window.
#[must_use]
pub fn at(base: u64, off: u64, len: u64) -> Option<u64> {
    let a = base.checked_add(off)?;
    if a < NULL_PAGE_END {
        return None;
    }
    host_sys::mem::range(a, len)?;
    Some(a)
}

/// The number at `base + off`, `None` when it may not be read.
#[must_use]
pub fn read<T: Scalar>(base: u64, off: u64) -> Option<T> {
    let a = at(base, off, T::SIZE as u64)?;
    let mut b = [0u8; 8];
    let b = &mut b[..T::SIZE];
    read_bytes(a, b).ok().map(|()| T::from_le(b))
}

/// Writes the number at `base + off`: `false` when it may not be written.
#[must_use]
pub fn write<T: Scalar>(base: u64, off: u64, v: T) -> bool {
    let Some(a) = at(base, off, T::SIZE as u64) else { return false };
    let mut b = [0u8; 8];
    v.to_le(&mut b[..T::SIZE]);
    match T::SIZE {
        4 if a.is_multiple_of(4) => GuestPtr::<u32>::new(a).write(u32::from_le_bytes([b[0], b[1], b[2], b[3]])).is_ok(),
        8 if a.is_multiple_of(8) => GuestPtr::<u64>::new(a).write(u64::from_le_bytes(b)).is_ok(),
        _ => write_bytes(a, &b[..T::SIZE]).is_ok(),
    }
}

/// A pointer at `base + off`: `None` when it may not be read or is 0.
#[must_use]
pub fn read_ptr(base: u64, off: u64) -> Option<u64> {
    read::<u64>(base, off).filter(|&p| p != 0)
}

/// A field of one of the game's records: its offset and its type.
pub struct Field<T> {
    off: u64,
    _t: PhantomData<fn() -> T>,
}

impl<T> Field<T> {
    /// The field `off` bytes into its record.
    #[must_use]
    pub const fn new(off: u64) -> Self {
        Self { off, _t: PhantomData }
    }

    /// Its offset.
    #[must_use]
    pub const fn offset(self) -> u64 {
        self.off
    }
}

impl<T: Scalar> Field<T> {
    /// The field of the record at `base`, `None` when it may not be read.
    #[must_use]
    pub fn read(self, base: u64) -> Option<T> {
        read(base, self.off)
    }

    /// Writes the field of the record at `base`: `false` when it may not be written.
    #[must_use]
    pub fn write(self, base: u64, v: T) -> bool {
        write(base, self.off, v)
    }
}

impl Field<u64> {
    /// The pointer the field holds, `None` when it may not be read or is null.
    #[must_use]
    pub fn read_ptr(self, base: u64) -> Option<u64> {
        read_ptr(base, self.off)
    }
}

impl<T> Clone for Field<T> {
    fn clone(&self) -> Self {
        *self
    }
}
impl<T> Copy for Field<T> {}
impl<T> core::fmt::Debug for Field<T> {
    fn fmt(&self, f: &mut core::fmt::Formatter<'_>) -> core::fmt::Result {
        write!(f, "Field(+{:#x})", self.off)
    }
}
