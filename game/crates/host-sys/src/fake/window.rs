//! An opt-in flat address space for testing kernels whose C interface takes the host address of guest zero.
//! Each thread reserves address space only. As on the real host, mapping a range backs its pages.
use core::ptr::NonNull;

pub(super) struct Window {
    base: NonNull<u8>,
    size: usize,
    mapped: Vec<(u64, u64)>,
}

/// Reserve an empty window for this thread. Map its readable and writable ranges with [`super::map`].
///
/// # Panics
///
/// When the stand-in already has memory, or the operating system cannot reserve the address space.
pub fn reserve_window(size: usize) {
    super::with(|h| {
        assert!(h.regions.is_empty() && h.flat.is_none() && size > 0);
        h.flat = Some(Window { base: os::reserve(size), size, mapped: Vec::new() });
    });
}

pub(crate) fn window_base(end: u64) -> Option<NonNull<u8>> {
    super::with(|h| h.flat.as_ref().filter(|w| end <= w.size as u64).map(|w| w.base))
}

impl Window {
    pub(super) fn map(&mut self, at: u64, len: usize) {
        let end = at.checked_add(len as u64).expect("guest range overflow");
        assert!(len > 0 && end <= self.size as u64);
        assert!(self.mapped.iter().all(|&(a, b)| end <= a || at >= b), "overlapping guest ranges");
        os::commit(self.base.as_ptr().wrapping_add(at as usize), len);
        self.mapped.push((at, end));
    }

    pub(super) fn range(&self, at: u64, len: u64) -> Option<NonNull<u8>> {
        let end = at.checked_add(len)?;
        if self.mapped.iter().any(|&(a, b)| at >= a && end <= b) {
            NonNull::new(self.base.as_ptr().wrapping_add(at as usize))
        } else {
            None
        }
    }
}

impl Drop for Window {
    fn drop(&mut self) {
        os::release(self.base, self.size);
    }
}

#[cfg(windows)]
mod os {
    use super::NonNull;
    use windows_sys::Win32::System::Memory::{
        MEM_COMMIT, MEM_RELEASE, MEM_RESERVE, PAGE_READWRITE, VirtualAlloc, VirtualFree,
    };

    pub(super) fn reserve(size: usize) -> NonNull<u8> {
        // SAFETY: request a fresh private reservation from the OS.
        NonNull::new(unsafe { VirtualAlloc(core::ptr::null(), size, MEM_RESERVE, PAGE_READWRITE) }.cast())
            .expect("guest window reservation")
    }
    pub(super) fn commit(p: *mut u8, len: usize) {
        // SAFETY: the caller checked this range against the reservation. Windows rounds to pages.
        assert!(!unsafe { VirtualAlloc(p.cast(), len, MEM_COMMIT, PAGE_READWRITE) }.is_null());
    }
    pub(super) fn release(p: NonNull<u8>, _: usize) {
        // SAFETY: p is the start of this reservation, owned solely by the dropping Window.
        unsafe { VirtualFree(p.as_ptr().cast(), 0, MEM_RELEASE) };
    }
}

#[cfg(unix)]
mod os {
    use super::NonNull;

    pub(super) fn reserve(size: usize) -> NonNull<u8> {
        // SAFETY: a new anonymous inaccessible mapping, without a file.
        let p = unsafe {
            libc::mmap(core::ptr::null_mut(), size, libc::PROT_NONE, libc::MAP_PRIVATE | libc::MAP_ANONYMOUS, -1, 0)
        };
        assert_ne!(p, libc::MAP_FAILED);
        NonNull::new(p.cast()).expect("guest window reservation")
    }
    pub(super) fn commit(p: *mut u8, n: usize) {
        // SAFETY: sysconf takes a numeric query. mprotect covers pages of the caller's reservation.
        let page = usize::try_from(unsafe { libc::sysconf(libc::_SC_PAGESIZE) }).expect("page size");
        let skip = p.addr() % page;
        assert_eq!(
            unsafe { libc::mprotect(p.wrapping_sub(skip).cast(), n + skip, libc::PROT_READ | libc::PROT_WRITE) },
            0
        );
    }
    pub(super) fn release(p: NonNull<u8>, size: usize) {
        // SAFETY: this is the extent originally mapped, owned solely by the dropping Window.
        unsafe { libc::munmap(p.as_ptr().cast(), size) };
    }
}
