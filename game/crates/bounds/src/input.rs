use super::{Error, layout::WINDOW};
use native_hook::mem;

pub fn copy(at: u64, dst: &mut [u8]) -> Result<(), Error> {
    mem::hook_read(at, dst).then_some(()).ok_or(Error::Range)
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
