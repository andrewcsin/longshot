use crate::input;
use crate::{Error, Output, ffi, layout::*};
use game_sites::SiteCx;

pub fn model_box(cx: &mut SiteCx, fz: i32, check: bool, frame: &mut [Output]) -> Result<Output, Error> {
    let guest = cx.guest();
    let image = host_sys::info::image_span();
    let bottom = guest.sp().checked_sub(BOX_SAVED).ok_or(Error::Range)?;
    let mut saved = [0u8; BOX_SAVED as usize];
    for (word, register) in saved.as_chunks_mut::<8>().0.iter_mut().zip([29, 30].into_iter().chain((19..=28).rev())) {
        *word = guest.x(register).to_le_bytes();
    }
    for (i, slot) in frame[..3].iter_mut().enumerate() {
        *slot = Output::new(bottom + 32 * i as u64, 32, image)?;
        slot.expected.copy_from_slice(&saved[32 * i..32 * i + 32]);
    }
    let mut out = Output::new(guest.x(1), BOX_SIZE, image)?;
    let model = guest.x(0);
    let output = guest.x(1);
    let sp = guest.sp();
    let predicted = crate::model::compute(model, output, guest.x(2) as u32, sp, fz)?;
    let result = predicted.result;
    let left = &result.left;
    let mesh = left.parts & 1 != 0;
    let corners = left.parts & 2 != 0;
    let need_mesh = check && predicted.populated;
    let need_corners = check && predicted.transformed;
    if mesh || need_mesh {
        frame[3] = frame_output(
            image,
            sp - BOX_ARGUMENTS,
            [sp - BOX_LOCAL, output, model, left.holder].map(u64::to_le_bytes).as_flattened(),
            mesh,
        )?;
        frame[4] = frame_output(
            image,
            sp - BOX_ENTRY,
            [left.entry, left.local_box].map(u64::to_le_bytes).as_flattened(),
            mesh,
        )?;
        frame[5] = frame_output(image, sp - BOX_FINISHED, left.mesh_box.map(u32::to_le_bytes).as_flattened(), mesh)?;
        let mut key = [0; 12];
        key[..8].copy_from_slice(&model.to_le_bytes());
        key[8..].copy_from_slice(&left.key.to_le_bytes());
        frame[6] = frame_output(image, sp - BOX_MODEL_KEY, &key, mesh)?;
    }
    if corners || need_corners {
        let mut words = [0; 8];
        words[..4].copy_from_slice(&left.lo);
        words[4..].copy_from_slice(&left.hi);
        frame[7] = frame_output(image, sp - BOX_CORNERS, words.map(u32::to_le_bytes).as_flattened(), corners)?;
    }
    for (i, word) in result.bounds.iter().enumerate() {
        out.expected[4 * i..4 * i + 4].copy_from_slice(&word.to_le_bytes());
    }
    if !check {
        out.store();
    }
    Ok(out)
}

fn frame_output(image: (u64, u64), at: u64, bytes: &[u8], written: bool) -> Result<Output, Error> {
    let mut out = Output::new(at, bytes.len(), image)?;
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
    if bounds > WINDOW - (RECORD + 8) as u64 {
        return Err(Error::Range);
    }
    let record = u64::from_le_bytes(input::read(bounds, RECORD)?);
    let image = host_sys::info::image_span();
    let mut out = if record == 0 { Output::default() } else { Output::new(record, RECORD_SIZE, image)? };
    let sp = guest.sp();
    if record != 0 {
        let bottom = sp.checked_sub(SPHERE_SAVED).ok_or(Error::Range)?;
        frame[0] = Output::new(bottom, 16, image)?;
        frame[0].expected[..8].copy_from_slice(&guest.x(29).to_le_bytes());
        frame[0].expected[8..16].copy_from_slice(&guest.x(30).to_le_bytes());
    }
    crate::shadow::with_input(bounds, guest.x(1), sp, record, |bytes, n| {
        if n > 1 {
            frame[1] = Output::new(sp - LAST_PROJECTION, 20, image)?;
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
            fz,
            why: 0,
            spheres: 0,
            merged: 0,
            replaced: 0,
            left: 0,
            last: [0; 5],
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
