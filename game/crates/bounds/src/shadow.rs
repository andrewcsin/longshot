//! A private copy for the bounding-sphere check. Only the inputs selected by the descriptor are read.
//! Each used matrix gets a private slot. Read-only aliases can be duplicated, aliases of the output or frame decline.
use crate::{Error, ffi, layout::*, pieces::field};
use native_hook::mem;

pub const BOUNDS: u64 = 0;
pub const OWNER: u64 = 64;
const DESC: usize = 104;
pub const OUT: usize = 200;
pub const STACK: u64 = 400;
const DATA: usize = STACK as usize;

pub fn bounding(call: &ffi::BoundingSphere, record: u64) -> Result<Vec<u8>, Error> {
    let stack = call.stack;
    if !(FRAME..=WINDOW).contains(&stack) {
        return Err(Error::Range);
    }
    let frame = stack - FRAME;
    if mem::overlaps(record, 32, frame, FRAME) {
        return Err(Error::Alias);
    }
    let read = |base: u64, offset: usize, n: usize| {
        let span = field(base, offset, n as u64)?;
        let at = base + offset as u64;
        if mem::overlaps(at, n as u64, record, 32) || mem::overlaps(at, n as u64, frame, FRAME) {
            return Err(Error::Alias);
        }
        Ok(span)
    };
    read(call.bounds, RECORD, 8)?;
    let desc = read(call.bounds, DESCRIPTOR, 8)?.ld64(0);
    let palette = read(call.owner, PALETTE, 8)?.ld64(0);
    let spheres = read(desc, SPHERES, 8)?.ld64(0);
    let several = read(desc, SEVERAL, 1)?.ld8(0) != 0;
    let (n, indices, single) = if several {
        let count = read(desc, COUNT, 2)?.u16s(0, 1, 2).next().unwrap() as usize;
        let n = count.max(1);
        let at = read(desc, INDICES, 8)?.ld64(0);
        (n, Some(read(at, 0, 2 * n)?), 0)
    } else {
        (1, None, read(desc, SINGLE_INDEX, 2)?.u16s(0, 1, 2).next().unwrap())
    };
    let local = read(spheres, 0, SPHERE_SIZE * n)?;
    let sphere_at = DATA + 2 * n;
    let matrix_at = sphere_at + SPHERE_SIZE * n;
    let mut bytes = vec![0u8; matrix_at + MATRIX_SIZE * n];
    let mut pointer = |at: usize, val: usize| bytes[at..at + 8].copy_from_slice(&(val as u64).to_le_bytes());
    pointer(BOUNDS as usize + RECORD, OUT);
    pointer(BOUNDS as usize + DESCRIPTOR, DESC);
    pointer(OWNER as usize + PALETTE, matrix_at);
    pointer(DESC + SPHERES, sphere_at);
    pointer(DESC + INDICES, DATA);
    bytes[DESC + SEVERAL] = u8::from(several);
    bytes[DESC + COUNT..DESC + COUNT + 2].copy_from_slice(&(n as u16).to_le_bytes());
    copy(&mut bytes[OUT..OUT + RECORD_SIZE], field(record, 0, 32)?);
    if n > 1 {
        copy(
            &mut bytes[(STACK - STACK_RESIDUE) as usize..(STACK - STACK_RESIDUE + 12) as usize],
            field(stack - STACK_RESIDUE, 0, 12)?,
        );
    }
    copy(&mut bytes[sphere_at..matrix_at], local);
    for i in 0..n {
        let idx = indices.map_or(single, |s| s.u16s(2 * i, 1, 2).next().unwrap());
        let matrix = read(palette, idx as usize * MATRIX_SIZE, MATRIX_SIZE)?;
        let at = matrix_at + i * MATRIX_SIZE;
        copy(&mut bytes[at..at + MATRIX_SIZE], matrix);
        bytes[DATA + 2 * i..DATA + 2 * i + 2].copy_from_slice(&(i as u16).to_le_bytes());
    }
    Ok(bytes)
}
fn copy(dst: &mut [u8], span: mem::Span) {
    // SAFETY: every caller resolved the source for exactly the destination's length, in the separate guest window.
    unsafe {
        core::ptr::copy_nonoverlapping(span.ptr(), dst.as_mut_ptr(), dst.len());
    }
}
