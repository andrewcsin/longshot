//! Guarded, call-local inputs for the bounding-sphere kernel. The allocation is reused between calls.
use crate::{
    Error, ffi,
    input::{self, Inputs},
    layout::*,
    palette::{Palette, grow},
};
use core::cell::RefCell;

pub const BOUNDS: u64 = 0;
pub const OWNER: u64 = 64;
const DESC: usize = 104;
pub const OUT: usize = 200;
pub const STACK: u64 = 400;
const DATA: usize = STACK as usize;
thread_local! { static BYTES: RefCell<Vec<u8>> = const { RefCell::new(Vec::new()) }; }

pub fn with_input<T>(
    call: &ffi::BoundingSphere,
    record: u64,
    run: impl FnOnce(&mut [u8], usize) -> Result<T, Error>,
) -> Result<T, Error> {
    if record == 0 {
        return run(&mut [0; 64], 0);
    }
    let inputs = Inputs::new(record, 32, call.stack, FRAME)?;
    inputs.at(call.bounds, RECORD, 8)?;
    let desc = inputs.pointer(call.bounds, DESCRIPTOR)?;
    let palette = inputs.pointer(call.owner, PALETTE)?;
    let spheres = inputs.pointer(desc, SPHERES)?;
    let several = inputs.read::<1>(desc, SEVERAL)?[0] != 0;
    let (n, indices) = if several {
        let n = usize::from(u16::from_le_bytes(inputs.read(desc, COUNT)?)).max(1);
        (n, inputs.pointer(desc, INDICES)?)
    } else {
        (1, inputs.at(desc, SINGLE_INDEX, 2)?)
    };
    let sphere_at = DATA + 2 * n;
    let matrix_at = sphere_at + SPHERE_SIZE * n;
    BYTES.with_borrow_mut(|bytes| {
        grow(bytes, matrix_at)?;
        let mut pointer = |at: usize, val: usize| bytes[at..at + 8].copy_from_slice(&(val as u64).to_le_bytes());
        pointer(BOUNDS as usize + RECORD, OUT);
        pointer(BOUNDS as usize + DESCRIPTOR, DESC);
        pointer(DESC + SPHERES, sphere_at);
        pointer(DESC + INDICES, DATA);
        bytes[DESC + SEVERAL] = u8::from(several);
        bytes[DESC + COUNT..DESC + COUNT + 2].copy_from_slice(&(n as u16).to_le_bytes());
        input::copy(inputs.at(indices, 0, 2 * n)?, &mut bytes[DATA..sphere_at])?;
        input::copy(inputs.at(spheres, 0, SPHERE_SIZE * n)?, &mut bytes[sphere_at..matrix_at])?;
        let mut selected = Palette::new();
        for &bone in bytes[DATA..sphere_at].as_chunks::<2>().0 {
            selected.select(bone);
        }
        if !several {
            let index = [bytes[DATA], bytes[DATA + 1]];
            bytes[DESC + SINGLE_INDEX..DESC + SINGLE_INDEX + 2].copy_from_slice(&index);
        }
        let at = selected.copy(&inputs, palette, bytes, matrix_at)?;
        bytes[OWNER as usize + PALETTE..OWNER as usize + PALETTE + 8].copy_from_slice(&(at as u64).to_le_bytes());
        run(bytes, n)
    })
}
