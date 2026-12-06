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
impl Default for Palette {
    fn default() -> Self {
        Self::new()
    }
}
impl Palette {
    pub fn new() -> Self {
        Self { selected: [0; 1024], first: 1024, end: 0 }
    }
    pub fn clear(&mut self) {
        if self.any() {
            self.selected[self.first..self.end].fill(0);
        }
        self.first = 1024;
        self.end = 0;
    }
    pub fn select(&mut self, indices: &[[u8; 2]]) {
        let Some((first, rest)) = indices.split_first() else {
            return;
        };
        let first = usize::from(u16::from_le_bytes(*first));
        let mut word = first / 64;
        let mut mask = 1u64 << (first % 64);
        for &raw in rest {
            let i = usize::from(u16::from_le_bytes(raw));
            if i / 64 != word {
                self.insert(word, mask);
                word = i / 64;
                mask = 0;
            }
            mask |= 1u64 << (i % 64);
        }
        self.insert(word, mask);
    }
    fn insert(&mut self, word: usize, mask: u64) {
        self.first = self.first.min(word);
        self.end = self.end.max(word + 1);
        self.selected[word] |= mask;
    }
    pub fn any(&self) -> bool {
        self.end != 0
    }
    pub fn copy(&self, inputs: &Inputs, base: u64, bytes: &mut Vec<u8>, graph_end: usize) -> Result<usize, Error> {
        if !self.any() {
            return Ok(0);
        }
        let first = self.first * 64 + self.selected[self.first].trailing_zeros() as usize;
        let last_word = self.end - 1;
        let last = last_word * 64 + 64 - self.selected[last_word].leading_zeros() as usize;
        // Keep the entire synthetic palette beyond the frame and output so the
        // kernel's broad alias check can succeed. Align each full matrix to a cache line.
        grow(bytes, graph_end.checked_add(MATRIX_SIZE - 1 + last * MATRIX_SIZE).ok_or(Error::Range)?)?;
        let pad = bytes.as_ptr().wrapping_add(graph_end).align_offset(MATRIX_SIZE);
        let palette = graph_end + pad;
        // The first and last matrix cover both endpoint pages. With no other page
        // between them we can gather the entire palette interval, even for repeated
        // and out-of-order indices. A gap that aliases an output or is unreadable
        // falls back to the individual selected runs.
        let offset = first * MATRIX_SIZE;
        let length = (last - first) * MATRIX_SIZE;
        if let Ok(at) = inputs.at(base, offset, length)
            && ((at + length as u64 - 1) >> 12) <= (at >> 12) + 1
            && input::copy(at, &mut bytes[palette + offset..palette + offset + length]).is_ok()
        {
            return Ok(palette);
        }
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
