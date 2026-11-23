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

/// Atomic accesses of a guest word, for values the game's own threads read and write atomically (a counter, a flag word
/// another thread ORs into). Each is sequentially consistent, as the game's `ldaxr`/`stlxr` loops and the lifted
/// code's atomics are at least; each checks the address as [`GuestPtr::read`] does, and a write marks its pages.
macro_rules! guest_atomics {
    ($($t:ty => $atomic:ty),* $(,)?) => {$(
        impl GuestPtr<$t> {
            /// The atomic word's host form, after the address checks.
            fn atomic(self) -> Result<&'static $atomic, GuestError> {
                let p = checked(self.addr, size_of::<$t>() as u64, align_of::<$t>())?;
                // SAFETY: checked() returned a host pointer to size_of mapped bytes, aligned for the type (and so for
                // its atomic, which has the same size and alignment). The guest window is mapped for the whole run and
                // never moves, so the reference lives as long as the program; every access through it is atomic, which
                // is how the game's own threads touch such words.
                Ok(unsafe { <$atomic>::from_ptr(p.as_ptr().cast::<$t>()) })
            }

            /// The value now, read atomically.
            pub fn load_atomic(self) -> Result<$t, GuestError> {
                Ok(self.atomic()?.load(core::sync::atomic::Ordering::SeqCst))
            }

            /// Writes `value` atomically, and marks its pages.
            pub fn store_atomic(self, value: $t) -> Result<(), GuestError> {
                self.atomic()?.store(value, core::sync::atomic::Ordering::SeqCst);
                host_sys::mem::mark(self.addr, size_of::<$t>() as u64);
                Ok(())
            }

            /// Writes `new` when the value is `current`, atomically: `Ok(Ok(current))` when it did (its pages marked),
            /// `Ok(Err(now))` with the value found when it did not.
            pub fn compare_exchange(self, current: $t, new: $t) -> Result<Result<$t, $t>, GuestError> {
                use core::sync::atomic::Ordering::SeqCst;
                let r = self.atomic()?.compare_exchange(current, new, SeqCst, SeqCst);
                if r.is_ok() {
                    host_sys::mem::mark(self.addr, size_of::<$t>() as u64);
                }
                Ok(r)
            }

            /// ORs `bits` into the value atomically, and marks its pages: the value before.
            pub fn fetch_or(self, bits: $t) -> Result<$t, GuestError> {
                let before = self.atomic()?.fetch_or(bits, core::sync::atomic::Ordering::SeqCst);
                host_sys::mem::mark(self.addr, size_of::<$t>() as u64);
                Ok(before)
            }
        }
    )*};
}
guest_atomics!(
    u8 => core::sync::atomic::AtomicU8,
    u16 => core::sync::atomic::AtomicU16,
    u32 => core::sync::atomic::AtomicU32,
    u64 => core::sync::atomic::AtomicU64,
);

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
    fn atomics_read_swap_and_or_with_marks() {
        setup();
        let w = GuestPtr::<u32>::new(BASE + 0x20);
        w.store_atomic(5).unwrap();
        assert_eq!(w.load_atomic(), Ok(5));
        assert_eq!(w.compare_exchange(4, 9), Ok(Err(5)), "a stale value: nothing written");
        assert_eq!(w.compare_exchange(5, 9), Ok(Ok(5)));
        assert_eq!(w.fetch_or(0x10), Ok(9));
        assert_eq!(w.load_atomic(), Ok(0x19));
        assert_eq!(fake::marks(), [(BASE + 0x20, 4), (BASE + 0x20, 4), (BASE + 0x20, 4)], "the three writes, not the miss");
        let b = GuestPtr::<u8>::new(BASE + 0x23);
        assert_eq!(b.load_atomic(), Ok(0));
        b.store_atomic(1).unwrap();
        assert_eq!(fake::read(BASE + 0x20, 4), [0x19, 0, 0, 1]);
        assert_eq!(GuestPtr::<u32>::new(BASE + 2).load_atomic(), Err(GuestError::Misaligned { addr: BASE + 2, align: 4 }));
        assert!(GuestPtr::<u32>::new(0x40).fetch_or(1).is_err());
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
