//! Gather just the bone matrices selected by this call. A matrix shared by several
//! meshes is copied once. Consecutive selected matrices take one guarded read.
use crate::{
    Error,
    input::{self, Inputs},
    layout::MATRIX_SIZE,
};

pub struct Palette {
    selected: [u64; 1024],
    first: usize,
    end: usize,
}
impl Palette {
    pub fn new() -> Self {
        Self { selected: [0; 1024], first: 1024, end: 0 }
    }
    pub fn select(&mut self, index: [u8; 2]) {
        let i = usize::from(u16::from_le_bytes(index));
        let word = i / 64;
        self.first = self.first.min(word);
        self.end = self.end.max(word + 1);
        self.selected[word] |= 1 << (i % 64);
    }
    pub fn any(&self) -> bool {
        self.end != 0
    }
    pub fn copy(&self, inputs: &Inputs, base: u64, bytes: &mut Vec<u8>, graph_end: usize) -> Result<usize, Error> {
        let mut next = (self.first..self.end)
            .flat_map(|w| {
                let mut mask = self.selected[w];
                core::iter::from_fn(move || {
                    if mask == 0 {
                        return None;
                    }
                    let bit = mask.trailing_zeros() as usize;
                    mask &= mask - 1;
                    Some(w * 64 + bit)
                })
            })
            .peekable();
        let Some(&first) = next.peek() else {
            return Ok(0);
        };
        // Keep the guest's u16 indices. The first used slot follows the descriptor graph.
        let palette = graph_end.saturating_sub(first * MATRIX_SIZE);
        let last_word = self.end - 1;
        let last = last_word * 64 + 64 - self.selected[last_word].leading_zeros() as usize;
        grow(bytes, palette + last * MATRIX_SIZE)?;
        while let Some(first) = next.next() {
            let mut end = first + 1;
            while next.next_if_eq(&end).is_some() {
                end += 1;
            }
            let offset = first * MATRIX_SIZE;
            let length = (end - first) * MATRIX_SIZE;
            let at = palette + offset;
            input::copy(inputs.at(base, offset, length)?, &mut bytes[at..at + length])?;
        }
        Ok(palette)
    }
}
pub fn grow(bytes: &mut Vec<u8>, end: usize) -> Result<(), Error> {
    if bytes.len() < end {
        bytes.try_reserve(end - bytes.len()).map_err(|_| Error::Range)?;
        bytes.resize(end, 0);
    }
    Ok(())
}
