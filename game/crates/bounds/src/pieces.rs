use crate::input;
use crate::{Error, Output, ffi, layout::*};
use game_sites::SiteCx;

// Resolve a dense model-box frame once. Sparse fake mappings and protected
// holes retain individual validation of the groups this call actually writes.
struct BoxFrame {
    bottom: u64,
    base: Option<*mut u8>,
    image: (u64, u64),
}
impl BoxFrame {
    fn new(sp: u64, image: (u64, u64)) -> Result<Self, Error> {
        let bottom = sp.checked_sub(BOX_FRAME as u64).ok_or(Error::Range)?;
        let (start, end) = image;
        let base = if end > start && native_hook::mem::overlaps(bottom, BOX_FRAME as u64, start, end - start) {
            None
        } else {
            native_hook::mem::host(bottom, BOX_FRAME as u64)
        };
        Ok(Self { bottom, base, image })
    }
    fn output(&self, at: u64, len: usize) -> Result<Output, Error> {
        if let Some(base) = self.base {
            let offset = (at - self.bottom) as usize;
            debug_assert!(offset + len <= BOX_FRAME);
            Ok(Output { ptr: base.wrapping_add(offset), at, len, ..Output::default() })
        } else {
            Output::new(at, len, self.image)
        }
    }
}
pub fn model_box(cx: &mut SiteCx, fz: i32, check: bool, frame: &mut [Output]) -> Result<Output, Error> {
    let guest = cx.guest();
    let image = host_sys::info::image_span();
    let stack = BoxFrame::new(guest.sp(), image)?;
    let bottom = guest.sp() - BOX_SAVED;
    let mut saved = [0u8; BOX_SAVED as usize];
    for (word, register) in saved.as_chunks_mut::<8>().0.iter_mut().zip([29, 30].into_iter().chain((19..=28).rev())) {
        *word = guest.x(register).to_le_bytes();
    }
    for (i, slot) in frame[..3].iter_mut().enumerate() {
        *slot = stack.output(bottom + 32 * i as u64, 32)?;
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
            &stack,
            sp - BOX_ARGUMENTS,
            [sp - BOX_LOCAL, output, model, left.holder].map(u64::to_le_bytes).as_flattened(),
            mesh,
        )?;
        frame[4] = frame_output(
            &stack,
            sp - BOX_ENTRY,
            [left.entry, left.local_box].map(u64::to_le_bytes).as_flattened(),
            mesh,
        )?;
        frame[5] = frame_output(&stack, sp - BOX_FINISHED, left.mesh_box.map(u32::to_le_bytes).as_flattened(), mesh)?;
        let mut key = [0; 12];
        key[..8].copy_from_slice(&model.to_le_bytes());
        key[8..].copy_from_slice(&left.key.to_le_bytes());
        frame[6] = frame_output(&stack, sp - BOX_MODEL_KEY, &key, mesh)?;
    }
    if corners || need_corners {
        let mut words = [0; 8];
        words[..4].copy_from_slice(&left.lo);
        words[4..].copy_from_slice(&left.hi);
        frame[7] = frame_output(&stack, sp - BOX_CORNERS, words.map(u32::to_le_bytes).as_flattened(), corners)?;
    }
    for (i, word) in result.bounds.iter().enumerate() {
        out.expected[4 * i..4 * i + 4].copy_from_slice(&word.to_le_bytes());
    }
    if !check {
        out.store();
    }
    Ok(out)
}

fn frame_output(stack: &BoxFrame, at: u64, bytes: &[u8], written: bool) -> Result<Output, Error> {
    let mut out = stack.output(at, bytes.len())?;
    if written {
        out.expected[..bytes.len()].copy_from_slice(bytes);
    } else if let Some(incoming) = out.read() {
        out.expected = incoming;
    } else {
        out.unknown = true;
    }
    Ok(out)
}

pub fn bounding_sphere(cx: &mut SiteCx, fz: i32, check: bool, frame: &mut [Output]) -> Result<Output, Error> {
    let guest = cx.guest();
    let bounds = guest.x(0);
    if bounds > WINDOW - (RECORD + 8) as u64 {
        return Err(Error::Range);
    }
    let mut header = input::Record::<{ RECORD + 8 }>::starting_at(bounds, RECORD, 8);
    let record = header.pointer(RECORD)?;
    let image = host_sys::info::image_span();
    let mut out = if record == 0 { Output::default() } else { Output::new(record, RECORD_SIZE, image)? };
    let sp = guest.sp();
    if record != 0 {
        header.expand();
        let bottom = sp.checked_sub(SPHERE_SAVED).ok_or(Error::Range)?;
        frame[0] = Output::new(bottom, 16, image)?;
        frame[0].expected[..8].copy_from_slice(&guest.x(29).to_le_bytes());
        frame[0].expected[8..16].copy_from_slice(&guest.x(30).to_le_bytes());
    }
    crate::shadow::with_input(bounds, &header, guest.x(1), sp, record, |bytes, n| {
        if n > 1 {
            frame[1] = Output::new(sp - LAST_PROJECTION, 20, image)?;
        }
        // Check mode snapshots the record's incoming tail, which the call keeps unless a sphere replaces it whole.
        let mut tail_known = true;
        if check && record != 0 {
            if n == 1 {
                out.len = 20;
            }
            match out.read() {
                Some(incoming) => out.expected = incoming,
                None => tail_known = false,
            }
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
        // At the float control the kernel's proof had (native_hook::fp), the caller's put back after.
        let done = native_hook::fp::at_default(|| {
            // SAFETY: every selected pointer addresses the private buffer for the duration of this call.
            unsafe { kernel(&mut call) }
        });
        if done == 0 {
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
            let done = native_hook::fp::at_default(|| {
                // SAFETY: the private graph and all its ranges are unchanged.
                unsafe { kernel(&mut call) }
            });
            if done == 0 {
                return Err(Error::Other);
            }
        }
        if n > 1 {
            frame[1].expected[..20].copy_from_slice(call.last.map(u32::to_le_bytes).as_flattened());
        }
        if record != 0 {
            out.expected.copy_from_slice(&bytes[crate::shadow::OUT..crate::shadow::OUT + RECORD_SIZE]);
            if check && call.replaced == 0 && !tail_known {
                out.len = 20;
            }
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
