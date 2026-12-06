use crate::input;
use crate::{Error, Output, ffi, layout::*};
use game_sites::SiteCx;
use native_hook::mem;

pub fn model_box(cx: &mut SiteCx, fz: i32, check: bool, frame: &mut [Output]) -> Result<Output, Error> {
    let guest = cx.guest();
    let bottom = guest.sp().checked_sub(BOX_SAVED).ok_or(Error::Range)?;
    let mut saved = [0u8; BOX_SAVED as usize];
    for (word, register) in saved.as_chunks_mut::<8>().0.iter_mut().zip([29, 30].into_iter().chain((19..=28).rev())) {
        *word = guest.x(register).to_le_bytes();
    }
    for (i, slot) in frame[..3].iter_mut().enumerate() {
        *slot = Output::new(bottom + 32 * i as u64, 32)?;
        slot.expected.copy_from_slice(&saved[32 * i..32 * i + 32]);
    }
    let mut out = Output::new(guest.x(1), BOX_SIZE)?;
    let call = ffi::BoxCall {
        mem: core::ptr::null_mut(),
        end: WINDOW,
        model: guest.x(0),
        out: guest.x(1),
        flags: guest.x(2) as u32,
        stack: guest.sp(),
        shape_fn: SHAPE_FN,
        mesh_box_fn: MESH_BOX_FN,
        fz,
        fpsr: native_hook::regs::FPSR_FLAGS,
    };
    let predicted = crate::model::compute(&call)?;
    let result = predicted.result;
    let left = &result.left;
    let mesh = left.parts & 1 != 0;
    let corners = left.parts & 2 != 0;
    let need_mesh = check && predicted.populated;
    let need_corners = check && predicted.transformed;
    let sp = call.stack;
    if mesh || need_mesh {
        frame[3] = frame_output(
            sp - BOX_ARGUMENTS,
            [sp - BOX_LOCAL, call.out, call.model, left.holder].map(u64::to_le_bytes).as_flattened(),
            mesh,
        )?;
        frame[4] =
            frame_output(sp - BOX_ENTRY, [left.entry, left.local_box].map(u64::to_le_bytes).as_flattened(), mesh)?;
        frame[5] = frame_output(sp - BOX_FINISHED, left.mesh_box.map(u32::to_le_bytes).as_flattened(), mesh)?;
        let mut key = [0; 12];
        key[..8].copy_from_slice(&call.model.to_le_bytes());
        key[8..].copy_from_slice(&left.key.to_le_bytes());
        frame[6] = frame_output(sp - BOX_MODEL_KEY, &key, mesh)?;
    }
    if corners || need_corners {
        let mut words = [0; 8];
        words[..4].copy_from_slice(&left.lo);
        words[4..].copy_from_slice(&left.hi);
        frame[7] = frame_output(sp - BOX_CORNERS, words.map(u32::to_le_bytes).as_flattened(), corners)?;
    }
    for (i, word) in result.bounds.iter().enumerate() {
        out.expected[4 * i..4 * i + 4].copy_from_slice(&word.to_le_bytes());
    }
    if !check {
        out.store();
    }
    Ok(out)
}

fn frame_output(at: u64, bytes: &[u8], written: bool) -> Result<Output, Error> {
    let mut out = Output::new(at, bytes.len())?;
    if written {
        out.expected[..bytes.len()].copy_from_slice(bytes);
    } else {
        out.expected = out.read()?;
    }
    Ok(out)
}

pub fn bounding_sphere(cx: &mut SiteCx, fz: i32, check: bool, frame: &mut [Output]) -> Result<Output, Error> {
    let guest = cx.guest();
    let bounds = guest.x(0);
    let record = u64::from_le_bytes(input::read(bounds, RECORD)?);
    let mut out = if record == 0 { Output::default() } else { Output::new(record, RECORD_SIZE)? };
    let call = ffi::BoundingSphere {
        mem: core::ptr::null_mut(),
        bounds,
        owner: guest.x(1),
        stack: guest.sp(),
        fz,
        why: 0,
        spheres: 0,
        merged: 0,
        replaced: 0,
        left: 0,
        last: [0; 5],
    };
    let sp = call.stack;
    if record != 0 {
        let bottom = sp.checked_sub(SPHERE_SAVED).ok_or(Error::Range)?;
        frame[0] = Output::new(bottom, 16)?;
        frame[0].expected[..8].copy_from_slice(&guest.x(29).to_le_bytes());
        frame[0].expected[8..16].copy_from_slice(&guest.x(30).to_le_bytes());
    }
    crate::shadow::with_input(&call, record, |bytes, n| {
        if n > 1 {
            frame[1] = Output::new(sp - LAST_PROJECTION, 20)?;
        }
        if check && record != 0 {
            if n == 1 {
                out.len = 20;
            }
            out.expected = out.read()?;
            bytes[crate::shadow::OUT..crate::shadow::OUT + RECORD_SIZE].copy_from_slice(&out.expected);
        }
        let mut call = ffi::BoundingSphere {
            mem: bytes.as_mut_ptr(),
            bounds: crate::shadow::BOUNDS,
            owner: crate::shadow::OWNER,
            stack: crate::shadow::STACK,
            ..call
        };
        #[cfg(test)]
        let kernel = super::tests::BSPHERE_KERNEL.get();
        #[cfg(not(test))]
        let kernel = ffi::bounds_bsphere_800a8400;
        // SAFETY: every selected pointer addresses the private buffer for the duration of this call.
        if unsafe { kernel(&mut call) } == 0 {
            return Err(match call.why {
                1 => Error::Range,
                2 => Error::Alias,
                3 => Error::Float,
                _ => Error::Other,
            });
        }
        // Only a whole-record replacement reads the incoming stack tail. In check mode replay that
        // path with its actual tail and original destination, so a broken kernel copy remains visible.
        if check && call.replaced != 0 {
            let at = (crate::shadow::STACK - STACK_RESIDUE) as usize;
            input::copy(sp - STACK_RESIDUE, &mut bytes[at..at + 12])?;
            bytes[crate::shadow::OUT..crate::shadow::OUT + RECORD_SIZE].copy_from_slice(&out.expected);
            // SAFETY: the private graph and all its ranges are unchanged.
            if unsafe { kernel(&mut call) } == 0 {
                return Err(Error::Other);
            }
        }
        if n > 1 {
            frame[1].expected[..20].copy_from_slice(call.last.map(u32::to_le_bytes).as_flattened());
        }
        if record != 0 {
            out.expected.copy_from_slice(&bytes[crate::shadow::OUT..crate::shadow::OUT + RECORD_SIZE]);
            if !check {
                if call.replaced != 0 {
                    input::copy(sp - STACK_RESIDUE, &mut out.expected[20..])?;
                } else {
                    out.len = 20;
                }
                out.store();
            }
        }
        Ok(out)
    })
}

pub fn merge(cx: &mut SiteCx, fz: i32, check: bool, _frame: &mut [Output]) -> Result<Output, Error> {
    let guest = cx.guest();
    let [dest, a, b] = [guest.x(0), guest.x(1), guest.x(2)];
    let mut out = Output::new(dest, RECORD_SIZE)?;
    let mut scratch = [0u8; 160];
    let out_at = RECORD_SIZE;
    let input_at = |at: u64, separate: usize| {
        if mem::overlaps(at, 32, dest, 32) { (out_at as i64 + (at as i64 - dest as i64)) as usize } else { separate }
    };
    if a > WINDOW - 32 || b > WINDOW - 32 {
        return Err(Error::Range);
    }
    let first = input_at(a, 96);
    let second = input_at(b, 128);
    if check {
        scratch[32..64].copy_from_slice(&out.read()?);
    }
    input::copy(a, &mut scratch[first..first + 20])?;
    input::copy(b, &mut scratch[second..second + 20])?;
    let radius = |at: usize| f32::from_le_bytes(scratch[at + 16..at + 20].try_into().unwrap());
    let (selected, src) = if radius(first) > radius(second) { (a, first) } else { (b, second) };
    let mut call =
        ffi::Merge { mem: scratch.as_mut_ptr(), out: 32, a: first as u64, b: second as u64, fz, why: 0, path: 0 };
    // First find the path using only the two centres and radii; only a containing sphere supplies a tail.
    let before = scratch;
    #[cfg(test)]
    let kernel = super::tests::MERGE_KERNEL.get();
    #[cfg(not(test))]
    let kernel = ffi::bounds_sphere_800a8000;
    // SAFETY: all three ranges and any overlap between the output and inputs are represented in scratch.
    if unsafe { ffi::bounds_sphere_800a8000(&mut call) } == 0 {
        return Err(if call.why == 6 { Error::Path } else { Error::Float });
    }
    let containing = call.path == 1;
    if containing || check {
        scratch = before;
        if containing {
            input::copy(selected + 20, &mut scratch[src + 20..src + 32])?;
        }
        // SAFETY: same private allocation and ranges, now with the selected copy source's complete tail.
        if unsafe { kernel(&mut call) } == 0 {
            return Err(Error::Float);
        }
    }
    out.expected.copy_from_slice(&scratch[32..64]);
    out.len = if containing { 32 } else { 20 };
    if !check {
        out.store();
    }
    Ok(out)
}
