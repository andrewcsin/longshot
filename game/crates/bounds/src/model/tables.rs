//! Index, shape and entry tables can share a page. The snapshot copies from the lowest table to the end of its page,
//! a page the routine reads on the call, so it can hold bytes the routine skips. Only the current call owns this
//! snapshot. A failed copy leaves the original field-level path available.
use super::{Error, Inputs, MESH_ENTRY_SIZE, Mesh, SHAPE_KEY, input};

const PAGE: usize = 4096;
pub struct TablePage([u8; PAGE]);
impl Default for TablePage {
    fn default() -> Self {
        Self([0; PAGE])
    }
}
#[derive(Clone, Copy)]
pub struct View<'a> {
    start: u64,
    data: &'a [u8],
}
impl TablePage {
    pub fn load(&mut self, inputs: &Inputs, indices: u64, size: usize, shapes: u64, entries: u64) -> View<'_> {
        let start = indices.min(shapes).min(entries);
        let end = (start | ((PAGE - 1) as u64)).saturating_add(1);
        let live = indices.checked_add(size as u64).is_some_and(|p| p <= end) && shapes < end && entries < end;
        let size = (end - start) as usize;
        let data = if live && inputs.at(start, 0, size).is_ok() && input::copy(start, &mut self.0[..size]).is_ok() {
            &self.0[..size]
        } else {
            &[]
        };
        View { start, data }
    }
}
impl View<'_> {
    pub fn present(&self) -> bool {
        !self.data.is_empty()
    }
    pub fn bytes(&self, at: u64, len: usize) -> Option<&[u8]> {
        let offset = usize::try_from(at.checked_sub(self.start)?).ok()?;
        self.data.get(offset..)?.get(..len)
    }
    // Every byte present passed the address and output/frame alias checks as one range.
    pub(super) fn resolve(&self, slot: u64, entries: u64, m: &mut Mesh) -> Result<bool, Error> {
        let Some(shape) = self.bytes(slot, 8) else { return Ok(false) };
        m.shape = u64::from_le_bytes(shape.try_into().unwrap());
        let at = m.shape.checked_add(SHAPE_KEY as u64).ok_or(Error::Range)?;
        let Some(key) = self.bytes(at, 2) else { return Ok(false) };
        m.key = u16::from_le_bytes(key.try_into().unwrap());
        m.entry = entries.checked_add(u64::from(m.key) * MESH_ENTRY_SIZE as u64).ok_or(Error::Range)?;
        let Some(record) = self.bytes(m.entry, 8) else { return Ok(false) };
        m.record = u64::from_le_bytes(record.try_into().unwrap());
        Ok(true)
    }
}
