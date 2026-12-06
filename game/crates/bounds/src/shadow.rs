//! Guarded, call-local inputs for the bounding-sphere kernel. The allocation is reused between calls.
use crate::{
    Error,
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
thread_local! { static SCRATCH: RefCell<(Vec<u8>,Palette)> = RefCell::default(); }

pub fn with_input<T>(
    bounds: u64,
    header: &input::Record<{ RECORD + 8 }>,
    owner: u64,
    stack: u64,
    record: u64,
    run: impl FnOnce(&mut [u8], usize) -> Result<T, Error>,
) -> Result<T, Error> {
    if record == 0 {
        return run(&mut [0; 64], 0);
    }
    let inputs = Inputs::new(record, 32, stack, FRAME)?;
    inputs.at(bounds, RECORD, 8)?;
    inputs.at(bounds, DESCRIPTOR, 8)?;
    let desc = header.pointer(DESCRIPTOR)?;
    // Every answered call reads the sphere pointer at 64 and the flag at 90, so this copy's two ends are the routine's
    // own loads. The index array's pointer at 32 is read only when the flag selects several spheres.
    let fields = input::Record::<{ SEVERAL + 1 - SPHERES }>::new(desc.checked_add(SPHERES as u64).ok_or(Error::Range)?);
    let palette = inputs.pointer(owner, PALETTE)?;
    inputs.at(desc, SPHERES, 8)?;
    let spheres = fields.pointer(0)?;
    inputs.at(desc, SEVERAL, 1)?;
    let several = fields.field::<1>(SEVERAL - SPHERES)?[0] != 0;
    let (n, indices) = if several {
        inputs.at(desc, COUNT, 2)?;
        let n = usize::from(u16::from_le_bytes(fields.field(COUNT - SPHERES)?)).max(1);
        (n, inputs.pointer(desc, INDICES)?)
    } else {
        (1, inputs.at(desc, SINGLE_INDEX, 2)?)
    };
    let sphere_at = DATA + 2 * n;
    let matrix_at = sphere_at + SPHERE_SIZE * n;
    SCRATCH.with_borrow_mut(|(bytes, selected)| {
        grow(bytes, matrix_at)?;
        let mut pointer = |at: usize, val: usize| bytes[at..at + 8].copy_from_slice(&(val as u64).to_le_bytes());
        pointer(BOUNDS as usize + RECORD, OUT);
        pointer(BOUNDS as usize + DESCRIPTOR, DESC);
        pointer(DESC + SPHERES, sphere_at);
        pointer(DESC + INDICES, DATA);
        bytes[DESC + SEVERAL] = u8::from(several);
        bytes[DESC + COUNT..DESC + COUNT + 2].copy_from_slice(&(n as u16).to_le_bytes());
        if several {
            input::copy(inputs.at(indices, 0, 2 * n)?, &mut bytes[DATA..sphere_at])?;
        } else {
            bytes[DATA..sphere_at].copy_from_slice(&fields.field::<2>(SINGLE_INDEX - SPHERES)?);
        }
        input::copy(inputs.at(spheres, 0, SPHERE_SIZE * n)?, &mut bytes[sphere_at..matrix_at])?;
        selected.clear();
        selected.select(bytes[DATA..sphere_at].as_chunks::<2>().0);
        if !several {
            let index = [bytes[DATA], bytes[DATA + 1]];
            bytes[DESC + SINGLE_INDEX..DESC + SINGLE_INDEX + 2].copy_from_slice(&index);
        }
        let at = selected.copy(&inputs, palette, bytes, matrix_at)?;
        bytes[OWNER as usize + PALETTE..OWNER as usize + PALETTE + 8].copy_from_slice(&(at as u64).to_le_bytes());
        run(bytes, n)
    })
}
