/// The class of guest memory `[addr, addr + len)` is wholly in (`region::*`), 0 when it is not wholly mapped.
#[must_use]
pub fn region(addr: u64, len: u64) -> i32 {
    #[cfg(not(feature = "fake"))]
    {
        // SAFETY: a value call.
        unsafe { crate::ffi::hos_mem_region(addr, len) }
    }
    #[cfg(feature = "fake")]
    {
        if crate::fake::range(addr, len).is_some() { region::HEAP } else { 0 }
    }
}

/// [`region`]'s classes.
pub mod region {
    /// The game's image.
    pub const IMAGE: i32 = 1;
    /// Longshot's own objects.
    pub const SYSTEM: i32 = 2;
    /// The heap.
    pub const HEAP: i32 = 3;
    /// An address region the game mapped.
    pub const REGION: i32 = 4;
}

use core::ptr::NonNull;

/// A host pointer to the `len` guest bytes at `addr`, or `None` when any of them is outside the guest window
/// (or the range wraps). The pointer is valid for the whole run: the window is mapped once and never moves.
#[must_use]
pub fn range(addr: u64, len: u64) -> Option<NonNull<u8>> {
    #[cfg(not(feature = "fake"))]
    {
        // SAFETY: the host checks the range and returns null or a pointer into its mapped window.
        NonNull::new(unsafe { crate::ffi::hos_guest_bytes(addr, len) }.cast::<u8>())
    }
    #[cfg(feature = "fake")]
    {
        crate::fake::range(addr, len)
    }
}

/// The guest bytes at `addr` copied into `out` without ever faulting: `false` when any of them is outside the guest
/// window or, on Windows, on a page with no memory behind it now (the heap is committed as the game touches it, and
/// pages it gives back are decommitted: a plain read would fault and commit the page). For reads of memory the game
/// may have let go of (the mod API's `memory.read`); `out` is left as it was or part filled when `false`.
#[must_use]
pub fn copy_out(addr: u64, out: &mut [u8]) -> bool {
    if out.is_empty() {
        return true;
    }
    #[cfg(not(feature = "fake"))]
    {
        // SAFETY: out is writable for its length; the host checks the guest range and copies through the kernel
        // on Windows, so no page fault is taken.
        unsafe { crate::ffi::hos_mem_copy_out(addr, out.as_mut_ptr().cast(), out.len() as u64) != 0 }
    }
    #[cfg(feature = "fake")]
    {
        let Some(p) = crate::fake::range(addr, out.len() as u64) else { return false };
        // SAFETY: the stand-in's range is one of this thread's buffers, out.len() bytes long from p.
        unsafe { core::ptr::copy_nonoverlapping(p.as_ptr(), out.as_mut_ptr(), out.len()) };
        true
    }
}

/// `size` bytes of guest memory from the system region (`hos_sys_alloc`), aligned to `align`, zeroed and never
/// freed: its guest address, or `None` when the region is full. For what lives as long as the run and the game
/// reads (a table the lifted code follows, strings an event reads after its request returns).
#[must_use]
pub fn sys_alloc(size: u64, align: u64) -> Option<u64> {
    #[cfg(not(feature = "fake"))]
    {
        // SAFETY: a value call; the host takes its own lock.
        let a = unsafe { crate::ffi::hos_sys_alloc(size, align) };
        (a != 0).then_some(a)
    }
    #[cfg(feature = "fake")]
    {
        crate::fake::sys_alloc(size, align)
    }
}

/// Frees memory the host's C allocated and handed to the game side (a data rule's table the C published).
///
/// # Safety
///
/// `p` must be null or come from the host's allocator, and must not be used again.
pub unsafe fn free_host(p: *mut core::ffi::c_void) {
    #[cfg(not(feature = "fake"))]
    // SAFETY: the caller's contract.
    unsafe {
        crate::ffi::hos_free(p);
    }
    #[cfg(feature = "fake")]
    let _ = p;
}

/// Marks the pages of a range the game side wrote, as the lifted code's stores do, so the renderer's write
/// watch and the control bridge's watches see it.
pub fn mark(addr: u64, len: u64) {
    #[cfg(not(feature = "fake"))]
    {
        // (the host's size is 32 bits: a longer range in parts, each page marked once)
        const PART: u64 = 1 << 30;
        let mut at = addr;
        let mut left = len;
        while left > 0 {
            let n = left.min(PART);
            // SAFETY: stores into the host's mark table, one a page, for any address.
            unsafe { crate::ffi::hos_guest_mark(at, n as core::ffi::c_uint) };
            at = at.wrapping_add(n);
            left -= n;
        }
    }
    #[cfg(feature = "fake")]
    crate::fake::mark(addr, len);
}

/// Sleeps while the aligned 32-bit guest word at `addr` holds `expected`, at most `ms` milliseconds (`None`: no
/// limit): `true` when woken or the word changed, `false` when the time ran out (or the system has no such wait, or
/// `addr` is no aligned word of the window). A wake may be spurious: read the word again.
pub fn wait32(addr: u64, expected: u32, ms: Option<u32>) -> bool {
    #[cfg(not(feature = "fake"))]
    {
        // SAFETY: a value call; the host checks the address and only reads the word.
        unsafe { crate::ffi::hos_guest_wait32(addr, expected, ms.unwrap_or(u32::MAX)) != 0 }
    }
    #[cfg(feature = "fake")]
    {
        crate::fake::wait32(addr, expected, ms)
    }
}

/// Wakes one thread sleeping in [`wait32`] on the guest word at `addr`, or every one (`all`).
pub fn wake32(addr: u64, all: bool) {
    #[cfg(not(feature = "fake"))]
    // SAFETY: a value call; the host checks the address and does not write the word.
    unsafe {
        crate::ffi::hos_guest_wake32(addr, i32::from(all));
    }
    #[cfg(feature = "fake")]
    crate::fake::wake32(addr, all);
}
