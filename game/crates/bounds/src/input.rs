use super::{Error, layout::WINDOW};
use native_hook::mem;

pub fn copy(at: u64, dst: &mut [u8]) -> Result<(), Error> {
    mem::hook_read(at, dst).then_some(()).ok_or(Error::Range)
}

/// A check-mode snapshot of bytes the routine may never load: `false`, with no fault and no page committed, where the
/// guest has no memory behind them now. The caller leaves such bytes uncompared.
pub fn snapshot(at: u64, dst: &mut [u8]) -> bool {
    host_sys::mem::copy_out(at, dst)
}

pub fn read<const N: usize>(base: u64, offset: usize) -> Result<[u8; N], Error> {
    let at = base.checked_add(offset as u64).ok_or(Error::Range)?;
    let mut bytes = [0; N];
    copy(at, &mut bytes)?;
    Ok(bytes)
}

pub fn pointer(base: u64, offset: usize) -> Result<u64, Error> {
    Ok(u64::from_le_bytes(read(base, offset)?))
}

/// A fixed-size object read once. If a field on the path is mapped but padding is not,
/// keep the field-level fallback. A failed speculative copy is never consumed.
pub struct Record<const N: usize> {
    at: u64,
    bytes: Option<[u8; N]>,
    deferred: bool,
}
impl<const N: usize> Record<N> {
    #[inline]
    pub fn new(at: u64) -> Self {
        Self { at, bytes: read(at, 0).ok(), deferred: false }
    }
    /// Only speculate across the same pages as the known live field.
    pub fn starting_at(at: u64, field: usize, len: usize) -> Self {
        let covered = at.checked_add(N as u64 - 1).is_some_and(|end| {
            at >> 12 == (at + field as u64) >> 12 && end >> 12 == (at + (field + len - 1) as u64) >> 12
        });
        Self { at, bytes: if covered { read(at, 0).ok() } else { None }, deferred: !covered }
    }
    /// Both ends are now live, including when the object crosses a page.
    pub fn expand(&mut self) {
        if self.deferred {
            *self = Self::new(self.at);
        }
    }
    #[inline]
    pub fn field<const W: usize>(&self, offset: usize) -> Result<[u8; W], Error> {
        match &self.bytes {
            Some(bytes) => Ok(bytes[offset..offset + W].try_into().unwrap()),
            None => read(self.at, offset),
        }
    }
    pub fn pointer(&self, offset: usize) -> Result<u64, Error> {
        Ok(u64::from_le_bytes(self.field(offset)?))
    }
}

/// Read-only inputs of a whole function must be disjoint from both potential outputs.
pub struct Inputs {
    out: u64,
    size: u64,
    bottom: u64,
    frame: u64,
}
impl Inputs {
    pub fn new(out: u64, size: u64, sp: u64, frame: u64) -> Result<Self, Error> {
        let bottom = sp.checked_sub(frame).ok_or(Error::Range)?;
        if sp > WINDOW || out > WINDOW - size {
            return Err(Error::Range);
        }
        if mem::overlaps(out, size, bottom, frame) {
            return Err(Error::Alias);
        }
        Ok(Self { out, size, bottom, frame })
    }
    pub fn at(&self, base: u64, offset: usize, size: usize) -> Result<u64, Error> {
        let at = base.checked_add(offset as u64).ok_or(Error::Range)?;
        let n = size as u64;
        if n > WINDOW || at > WINDOW - n {
            return Err(Error::Range);
        }
        if mem::overlaps(at, n, self.out, self.size) || mem::overlaps(at, n, self.bottom, self.frame) {
            return Err(Error::Alias);
        }
        Ok(at)
    }
    pub fn read<const N: usize>(&self, base: u64, offset: usize) -> Result<[u8; N], Error> {
        read(self.at(base, offset, N)?, 0)
    }
    pub fn pointer(&self, base: u64, offset: usize) -> Result<u64, Error> {
        Ok(u64::from_le_bytes(self.read(base, offset)?))
    }
}
