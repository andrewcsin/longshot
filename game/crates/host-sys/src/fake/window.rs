//! An opt-in flat address space for testing kernels whose C interface takes the host address of guest zero.
//! Each thread reserves address space only. As on the real host, mapping a range backs its pages.
use core::ptr::NonNull;

// Windows reservation granularity, also a multiple of Linux page sizes.
const GRANULE: usize = 64 * 1024;

pub(super) struct Window {
    base: NonNull<u8>,
    size: usize,
    mapped: Vec<(u64, u64)>,
    sparse: Option<std::collections::BTreeMap<usize, NonNull<u8>>>,
}

/// Reserve an empty window for this thread. Map its readable and writable ranges with [`super::map`].
///
/// # Panics
///
/// When the stand-in already has memory, or the operating system cannot reserve the address space.
pub fn reserve_window(size: usize) {
    super::with(|h| {
        assert!(h.regions.is_empty() && h.flat.is_none() && size > 0);
        h.flat = Some(Window::new(size, false));
    });
}

pub(crate) fn window_base(end: u64) -> Option<NonNull<u8>> {
    super::with(|h| h.flat.as_ref().filter(|w| end <= w.size as u64).map(|w| w.base))
}

impl Window {
    fn new(size: usize, force_sparse: bool) -> Self {
        if !force_sparse && let Some(base) = os::reserve(None, size) {
            return Self { base, size, mapped: Vec::new(), sparse: None };
        }
        // RLIMIT_AS charges even inaccessible address space. Reserve only the granules the test maps.
        // An anchor separates simultaneous stand-in hosts. Exact-address requests never replace another mapping.
        let stride = size.next_multiple_of(GRANULE).max(1 << 30);
        let base = (1..)
            .map_while(|i: usize| i.checked_mul(stride))
            .take_while(|a| *a < 1usize << 46)
            .find_map(|a| os::reserve(Some(a), GRANULE))
            .expect("address for sparse guest window");
        Self { base, size, mapped: Vec::new(), sparse: Some([(0, base)].into_iter().collect()) }
    }
    pub(super) fn map(&mut self, at: u64, len: usize) {
        let end = at.checked_add(len as u64).expect("guest range overflow");
        assert!(len > 0 && end <= self.size as u64);
        assert!(self.mapped.iter().all(|&(a, b)| end <= a || at >= b), "overlapping guest ranges");
        if let Some(granules) = &mut self.sparse {
            for index in at as usize / GRANULE..=(end as usize - 1) / GRANULE {
                let offset = index * GRANULE;
                let start = (at as usize).saturating_sub(offset);
                let stop = (end as usize - offset).min(GRANULE);
                let p = granules.entry(index).or_insert_with(|| {
                    let addr = self.base.addr().get() + offset;
                    os::reserve(Some(addr), GRANULE).expect("backing address for sparse guest range")
                });
                // A Windows commit must stay within one reservation.
                os::commit(p.as_ptr().wrapping_add(start), stop - start);
                p.as_ptr().expose_provenance();
            }
        } else {
            os::commit(self.base.as_ptr().wrapping_add(at as usize), len);
        }
        self.mapped.push((at, end));
    }

    pub(super) fn range(&self, at: u64, len: u64) -> Option<NonNull<u8>> {
        let end = at.checked_add(len)?;
        if self.mapped.iter().any(|&(a, b)| at >= a && end <= b) {
            let p = if self.sparse.is_some() {
                core::ptr::with_exposed_provenance_mut(self.base.addr().get() + at as usize)
            } else {
                self.base.as_ptr().wrapping_add(at as usize)
            };
            NonNull::new(p)
        } else {
            None
        }
    }
}

impl Drop for Window {
    fn drop(&mut self) {
        if let Some(granules) = &self.sparse {
            for &p in granules.values() {
                os::release(p, GRANULE);
            }
        } else {
            os::release(self.base, self.size);
        }
    }
}

#[cfg(windows)]
mod os {
    use super::NonNull;
    use windows_sys::Win32::System::Memory::{
        MEM_COMMIT, MEM_RELEASE, MEM_RESERVE, PAGE_READWRITE, VirtualAlloc, VirtualFree,
    };

    pub(super) fn reserve(at: Option<usize>, size: usize) -> Option<NonNull<u8>> {
        // SAFETY: request a fresh private reservation from the OS.
        NonNull::new(unsafe { VirtualAlloc(at.unwrap_or(0) as *const _, size, MEM_RESERVE, PAGE_READWRITE) }.cast())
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

    pub(super) fn reserve(at: Option<usize>, size: usize) -> Option<NonNull<u8>> {
        // SAFETY: a new anonymous inaccessible mapping, without a file.
        let flags = libc::MAP_PRIVATE | libc::MAP_ANONYMOUS;
        #[cfg(any(target_os = "linux", target_os = "android"))]
        let flags = flags | libc::MAP_NORESERVE;
        // SAFETY: the address is only a hint. Without MAP_FIXED the OS will never displace an existing mapping.
        let p = unsafe { libc::mmap(at.unwrap_or(0) as *mut _, size, libc::PROT_NONE, flags, -1, 0) };
        if p == libc::MAP_FAILED {
            return None;
        }
        if at.is_some_and(|a| p.addr() != a) {
            // SAFETY: release precisely the alternate mapping just returned by mmap.
            unsafe { libc::munmap(p, size) };
            return None;
        }
        NonNull::new(p.cast())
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

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn sparse_backing_retains_the_offset_of_high_guest_pages() {
        let end = 1usize << 39;
        let mut window = Window::new(end, true);
        let cross = (2 * GRANULE - 4) as u64;
        window.map(cross, 8);
        let value = window.range(cross, 8).unwrap();
        // SAFETY: eight backed bytes of this test's range, including the granule boundary.
        unsafe {
            value.cast::<u64>().as_ptr().write_unaligned(u64::MAX);
        }
        for at in [32, 1 << 36, end - 4] {
            window.map(at as u64, 4);
            let ptr = window.range(at as u64, 4).unwrap().as_ptr();
            assert_eq!(ptr.addr(), window.base.addr().get() + at);
            // SAFETY: four aligned bytes of this test's new mapping.
            unsafe {
                ptr.cast::<u32>().write(17);
                assert_eq!(ptr.cast::<u32>().read(), 17);
            }
        }
    }
}
