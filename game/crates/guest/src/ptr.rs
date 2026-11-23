//! A guest address of a typed value.

use core::fmt;
use core::hash::{Hash, Hasher};
use core::marker::PhantomData;
use core::mem::{align_of, size_of};

use crate::{GuestError, Pod, checked};

/// A guest address of a value of type `T`.
///
/// It is a plain number, copied freely, and may be null or wrong: every [`read`](Self::read) and
/// [`write`](Self::write) checks it then (not in the null page, aligned for `T`, inside the guest window). A guest
/// pointer stored in guest memory is itself `Pod`, so `GuestPtr<GuestPtr<T>>::read` follows one.
///
/// A struct's field is reached with [`field`](Self::field) and its offset in the game's layout, which callers keep as
/// named constants (the `oot` crate's `layout` module), never as numbers in feature code.
#[repr(transparent)]
pub struct GuestPtr<T> {
    addr: u64,
    _t: PhantomData<fn() -> T>,
}

impl<T> GuestPtr<T> {
    /// The null pointer.
    pub const NULL: Self = Self::new(0);

    /// The value at guest address `addr`.
    #[must_use]
    pub const fn new(addr: u64) -> Self {
        Self { addr, _t: PhantomData }
    }

    /// The guest address.
    #[must_use]
    pub const fn addr(self) -> u64 {
        self.addr
    }

    /// Whether it is 0 (other addresses in the null page are refused when accessed, but are not "null" here).
    #[must_use]
    pub const fn is_null(self) -> bool {
        self.addr == 0
    }

    /// The same address as a pointer to another type.
    #[must_use]
    pub const fn cast<U>(self) -> GuestPtr<U> {
        GuestPtr::new(self.addr)
    }

    /// The field at `offset` bytes into the value, of type `U`. Wraps on overflow: an address past the window is
    /// refused when it is accessed.
    #[must_use]
    pub const fn field<U>(self, offset: u64) -> GuestPtr<U> {
        GuestPtr::new(self.addr.wrapping_add(offset))
    }

    /// `None` for null, the pointer otherwise.
    #[must_use]
    pub const fn non_null(self) -> Option<Self> {
        if self.addr == 0 { None } else { Some(self) }
    }
}

impl<T: Pod> GuestPtr<T> {
    /// The `i`-th value of an array that starts here.
    #[must_use]
    pub const fn index(self, i: u64) -> Self {
        Self::new(self.addr.wrapping_add(i.wrapping_mul(size_of::<T>() as u64)))
    }

    /// The value at the address now.
    pub fn read(self) -> Result<T, GuestError> {
        let p = checked(self.addr, size_of::<T>() as u64, align_of::<T>())?;
        // SAFETY: checked() returned a host pointer to size_of::<T>() mapped bytes, aligned for T (the guest address
        // is, and the window's base is page-aligned). T is Pod, so any bytes there are a valid T. The read is
        // volatile because the lifted code on other threads may write these bytes at any time.
        Ok(unsafe { core::ptr::read_volatile(p.as_ptr().cast::<T>()) })
    }

    /// Writes `value` at the address, and marks its pages as the lifted code's stores do.
    pub fn write(self, value: T) -> Result<(), GuestError> {
        let p = checked(self.addr, size_of::<T>() as u64, align_of::<T>())?;
        // SAFETY: as in read: size_of::<T>() mapped, aligned bytes. Pod has no padding, so every byte written is
        // initialized. Volatile for the same reason as the read.
        unsafe { core::ptr::write_volatile(p.as_ptr().cast::<T>(), value) };
        host_sys::mem::mark(self.addr, size_of::<T>() as u64);
        Ok(())
    }

    /// `N` values of an array that starts here.
    pub fn read_array<const N: usize>(self) -> Result<[T; N], GuestError> {
        self.cast::<[T; N]>().read()
    }
}

impl<T> GuestPtr<GuestPtr<T>> {
    /// The pointer stored at the address, followed: `None` when it is null.
    pub fn read_non_null(self) -> Result<Option<GuestPtr<T>>, GuestError> {
        Ok(self.read()?.non_null())
    }
}

impl<T> Clone for GuestPtr<T> {
    fn clone(&self) -> Self {
        *self
    }
}
impl<T> Copy for GuestPtr<T> {}
impl<T> PartialEq for GuestPtr<T> {
    fn eq(&self, other: &Self) -> bool {
        self.addr == other.addr
    }
}
impl<T> Eq for GuestPtr<T> {}
impl<T> Hash for GuestPtr<T> {
    fn hash<H: Hasher>(&self, state: &mut H) {
        self.addr.hash(state);
    }
}
impl<T> fmt::Debug for GuestPtr<T> {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        write!(f, "GuestPtr({:#x})", self.addr)
    }
}
impl<T> Default for GuestPtr<T> {
    fn default() -> Self {
        Self::NULL
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use host_sys::fake;

    const BASE: u64 = 0x8000_0000;

    fn setup() {
        fake::reset();
        fake::map(BASE, 0x100);
    }

    #[test]
    fn reads_what_was_written_and_marks_it() {
        setup();
        let p = GuestPtr::<u32>::new(BASE + 0x10);
        p.write(0xdead_beef).unwrap();
        assert_eq!(p.read(), Ok(0xdead_beef));
        assert_eq!(fake::marks(), [(BASE + 0x10, 4)]);
        assert_eq!(fake::read(BASE + 0x10, 4), 0xdead_beefu32.to_le_bytes());
    }

    #[test]
    fn refuses_null_misaligned_and_unmapped() {
        setup();
        assert_eq!(GuestPtr::<u64>::new(0).read(), Err(GuestError::Null { addr: 0 }));
        assert_eq!(GuestPtr::<u64>::new(0x18).read(), Err(GuestError::Null { addr: 0x18 }), "a field of null");
        assert_eq!(GuestPtr::<u64>::new(BASE + 4).read(), Err(GuestError::Misaligned { addr: BASE + 4, align: 8 }));
        assert_eq!(
            GuestPtr::<u64>::new(BASE + 0xfc).read(),
            Err(GuestError::Misaligned { addr: BASE + 0xfc, align: 8 })
        );
        assert_eq!(GuestPtr::<u64>::new(BASE + 0x100).read(), Err(GuestError::Unmapped { addr: BASE + 0x100, len: 8 }));
        assert!(GuestPtr::<u32>::new(BASE + 0xfc).read().is_ok(), "the last word");
        assert!(fake::marks().is_empty(), "a refused write marks nothing");
    }

    #[test]
    fn follows_a_pointer_and_its_fields() {
        setup();
        fake::write_u64(BASE, BASE + 0x40);
        fake::write_u32(BASE + 0x48, 7);
        let holder = GuestPtr::<GuestPtr<[u32; 4]>>::new(BASE);
        let obj = holder.read_non_null().unwrap().unwrap();
        assert_eq!(obj.field::<u32>(8).read(), Ok(7));
        assert_eq!(GuestPtr::<GuestPtr<u8>>::new(BASE + 0x80).read_non_null(), Ok(None));
        assert_eq!(GuestPtr::<u32>::new(BASE + 0x40).index(2).addr(), BASE + 0x48);
    }
}
