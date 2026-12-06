use native_hook::{check::Part, mem};
use std::{
    cell::{Cell, RefCell},
    ffi::c_void,
    ptr,
};

pub type Outcome<T = ()> = Result<T, &'static str>;
pub type Regions = Vec<(u64, u64)>;

pub fn plus(base: u64, offset: u64) -> Outcome<u64> {
    base.checked_add(offset).ok_or("range")
}
// Check mode's reads ahead of the routine (the copies' regions and the copies themselves) go through the guarded
// copy_out: a byte the routine may not read at this point never commits a page.
fn peek<const N: usize>(a: u64, off: u64) -> Outcome<[u8; N]> {
    let mut b = [0; N];
    if host_sys::mem::copy_out(plus(a, off)?, &mut b) { Ok(b) } else { Err("range") }
}
pub fn byte(a: u64, off: u64) -> Outcome<u32> {
    Ok(u32::from(peek::<1>(a, off)?[0]))
}
pub fn word(a: u64, off: u64) -> Outcome<u32> {
    Ok(u32::from_le_bytes(peek(a, off)?))
}
pub fn addr(a: u64, off: u64) -> Outcome<u64> {
    Ok(u64::from_le_bytes(peek(a, off)?))
}
pub extern "C" fn range<const CHECK: bool>(a: u64, n: u64) -> *mut c_void {
    if CHECK && let Some(p) = copied(a, n).filter(|p| !p.is_null()) {
        return p;
    }
    mem::host(a, n).unwrap_or(ptr::null_mut()).cast()
}
pub extern "C" fn read<const CHECK: bool>(a: u64, n: u64) -> *const c_void {
    range::<CHECK>(a, n).cast_const()
}

thread_local! {
    static MISSED_COPY: Cell<bool> = const { Cell::new(false) };
    static IMAGE_REFUSED: Cell<bool> = const { Cell::new(false) };
    static MARKS: RefCell<Regions> = const { RefCell::new(Vec::new()) };
    static COPIES: RefCell<Option<Vec<CopyRegion>>> = const { RefCell::new(None) };
}

pub extern "C" fn output<const CHECK: bool>(a: u64, n: u64) -> *mut c_void {
    let (lo, hi) = host_sys::info::image_span();
    if hi > lo && n != 0 && a < hi && a.saturating_add(n) > lo {
        IMAGE_REFUSED.set(true);
        return ptr::null_mut();
    }
    range::<CHECK>(a, n)
}
pub extern "C" fn writable<const CHECK: bool>(a: u64, n: u64) -> i32 {
    i32::from(!output::<CHECK>(a, n).is_null())
}

/// Direct-writing kernels receive a private copy of each destination in check mode.
pub extern "C" fn store<const CHECK: bool>(a: u64, n: u64) -> *mut c_void {
    let real = output::<false>(a, n);
    if real.is_null() {
        return real;
    }
    if CHECK && let Some(p) = copied(a, n) {
        if p.is_null() {
            MISSED_COPY.set(true);
        }
        return p;
    }
    MARKS.with_borrow_mut(|v| v.push((a, n)));
    real
}

fn copied(a: u64, n: u64) -> Option<*mut c_void> {
    COPIES.with_borrow_mut(|copies| {
        copies.as_mut().map(|parts| {
            for part in parts {
                if let Some(i) = a.checked_sub(part.a)
                    && i.checked_add(n).is_some_and(|end| end <= part.bytes.len() as u64)
                {
                    return part.bytes.as_mut_ptr().wrapping_add(i as usize).cast();
                }
            }
            ptr::null_mut()
        })
    })
}

pub fn missed_copy() -> bool {
    MISSED_COPY.get()
}
pub fn begin<const CHECK: bool>() {
    if CHECK {
        MISSED_COPY.set(false);
    }
    IMAGE_REFUSED.set(false);
    MARKS.with_borrow_mut(Vec::clear)
}
pub fn refused_image() -> bool {
    IMAGE_REFUSED.get()
}
pub fn mark() {
    MARKS.with_borrow_mut(|v| {
        let mut ranges = v.drain(..).filter(|&(_, len)| len != 0);
        let Some((mut start, mut len)) = ranges.next() else { return };
        for (addr, size) in ranges {
            let lo = start.min(addr);
            let hi = (start + len - 1).max(addr + size - 1);
            // The host marks whole 4 KiB pages. Fields on the same page need one mark.
            if (lo ^ hi) < 4096 {
                start = lo;
                len = hi - lo + 1;
            } else {
                mem::mark(start, len);
                (start, len) = (addr, size);
            }
        }
        mem::mark(start, len);
    })
}

pub struct CopyRegion {
    a: u64,
    bytes: Vec<u8>,
    real: *mut u8,
}
impl CopyRegion {
    pub fn diff(&mut self) -> Option<String> {
        let part =
            Part { real: self.real, buf: self.bytes.as_mut_ptr(), n: self.bytes.len(), what: "destination", unit: 0 };
        // SAFETY: the guest mapping is stable and the owning thread holds its private copy through comparison.
        unsafe { part.diff() }.map(|d| format!("{:#x} {d}", self.a))
    }
}
pub fn copies(mut ranges: Regions) -> Outcome {
    ranges.retain(|&(_, n)| n != 0);
    ranges.sort_unstable();
    let mut merged: Regions = Vec::new();
    for (a, n) in ranges {
        let end = plus(a, n)?;
        if let Some((start, len)) = merged.last_mut()
            && a < *start + *len
        {
            *len = (*start + *len).max(end) - *start;
        } else {
            merged.push((a, n))
        }
    }
    let mut parts = Vec::new();
    for (a, n) in merged {
        // Keep a corrupt count from committing the entire host to a diagnostic copy.
        if n > 64 * 1024 * 1024 {
            return Err("check span");
        }
        let real = mem::host(a, n).ok_or("range")?;
        let mut bytes = vec![0; n as usize];
        if !host_sys::mem::copy_out(a, &mut bytes) {
            return Err("range");
        }
        parts.push(CopyRegion { a, bytes, real });
    }
    COPIES.with_borrow_mut(|v| *v = Some(parts));
    Ok(())
}
pub fn take() -> Vec<CopyRegion> {
    COPIES.with_borrow_mut(Option::take).unwrap_or_default()
}

/// Publication plans validate all destinations and sources before making their first store.
/// The kernel interface guarantees the pointed-to result storage lives until publication ends.
pub struct Publication {
    dst: *mut u8,
    src: *const u8,
    len: usize,
}
impl Publication {
    pub fn new<const CHECK: bool>(a: u64, src: *const u8, len: u64) -> Outcome<Self> {
        let dst = store::<CHECK>(a, len).cast::<u8>();
        if dst.is_null() || src.is_null() {
            return Err("store");
        }
        Ok(Self { dst, src, len: len as usize })
    }
    pub fn value<const CHECK: bool, T>(a: u64, value: &T) -> Outcome<Self> {
        Self::new::<CHECK>(a, std::ptr::from_ref(value).cast(), std::mem::size_of::<T>() as u64)
    }
    /// SAFETY: the source still lives and is readable for the validated length.
    pub unsafe fn apply(self) {
        // SAFETY: caller keeps the source alive. store granted the destination.
        unsafe { ptr::copy(self.src, self.dst, self.len) }
    }
}
