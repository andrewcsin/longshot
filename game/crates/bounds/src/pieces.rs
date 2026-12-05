use crate::{Error, Output, ffi, layout::*};
use game_sites::SiteCx;
use native_hook::mem;

fn window() -> Result<*mut u8, Error> {
    host_sys::mem::kernel_window(WINDOW).map(core::ptr::NonNull::as_ptr).ok_or(Error::Range)
}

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
        mem: window()?,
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
    let mut result = ffi::BoxResult::default();
    #[cfg(test)]
    let kernel = super::tests::BOX_KERNEL.get();
    #[cfg(not(test))]
    let kernel = ffi::bounds_model_box_80ba37a0;
    // SAFETY: the kernel checks the full extent of every read against the flat guest window and writes only result.
    if unsafe { kernel(&call, &mut result) } == 0 {
        return Err(match result.why {
            1 => Error::Range,
            2 => Error::Alias,
            3 => Error::ClassFunction,
            4 => Error::PerVertex,
            5 => Error::Float,
            _ => Error::Other,
        });
    }
    // The check's destinations follow the guest inputs even if a faulty kernel omits a group.
    let left = &result.left;
    let mesh = left.parts & 1 != 0;
    let corners = left.parts & 2 != 0;
    let mut need_mesh = mesh;
    let mut need_corners = corners;
    if check {
        let count = word16(call.model, MODEL_MESH_COUNT)? as usize;
        need_mesh = count != 0;
        need_corners = need_mesh && model_has_corners(call.model, count)?;
    }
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
        out.expected = out.read();
    }
    Ok(out)
}

pub(super) fn word16(base: u64, offset: usize) -> Result<u16, Error> {
    Ok(field(base, offset, 2)?.u16s(0, 1, 2).next().unwrap() as u16)
}

// A single-bone mesh always transforms a box. A multi-bone mesh does so once per listed bone.
fn model_has_corners(model: u64, count: usize) -> Result<bool, Error> {
    let indices = field(model, MODEL_INDICES, 8)?.ld64(0);
    let shapes = field(model, MODEL_SHAPES, 8)?.ld64(0);
    let entries = field(model, MODEL_ENTRIES, 8)?.ld64(0);
    for index in field(indices, 0, (count * 2) as u64)?.u16s(0, count, 2) {
        let shape = field(shapes, index as usize * 8, 8)?.ld64(0);
        let key = word16(shape, SHAPE_KEY)?;
        let record = field(entries, usize::from(key) * MESH_ENTRY_SIZE, 8)?.ld64(0);
        if field(record, MESH_MULTI, 1)?.ld8(0) == 0 || word16(record, MESH_BONE_COUNT)? != 0 {
            return Ok(true);
        }
    }
    Ok(false)
}

pub fn bounding_sphere(cx: &mut SiteCx, fz: i32, check: bool, frame: &mut [Output]) -> Result<Output, Error> {
    let guest = cx.guest();
    let bounds = guest.x(0);
    let record = field(bounds, RECORD, 8)?.ld64(0);
    let mut out = if record == 0 { Output::default() } else { Output::new(record, RECORD_SIZE)? };
    let mut call = ffi::BoundingSphere {
        mem: window()?,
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
    if record != 0 {
        let sp = call.stack;
        if !(FRAME..=WINDOW).contains(&sp) {
            return Err(Error::Range);
        }
        frame[0] = Output::new(sp - SPHERE_SAVED, 16)?;
        frame[0].expected[..8].copy_from_slice(&guest.x(29).to_le_bytes());
        frame[0].expected[8..16].copy_from_slice(&guest.x(30).to_le_bytes());
        let desc = field(bounds, DESCRIPTOR, 8)?.ld64(0);
        if field(desc, SEVERAL, 1)?.ld8(0) != 0 {
            let count = field(desc, COUNT, 2)?.u16s(0, 1, 2).next().unwrap();
            if count > 1 {
                frame[1] = Output::new(sp - LAST_PROJECTION, 20)?;
            }
        }
    }
    let mut shadow;
    if check && record != 0 {
        shadow = crate::shadow::bounding(&call, record)?;
        call.mem = shadow.as_mut_ptr();
        call.bounds = crate::shadow::BOUNDS;
        call.owner = crate::shadow::OWNER;
        call.stack = crate::shadow::STACK;
    } else {
        shadow = Vec::new();
    }
    #[cfg(test)]
    let kernel = super::tests::BSPHERE_KERNEL.get();
    #[cfg(not(test))]
    let kernel = ffi::bounds_bsphere_800a8400;
    // SAFETY: on the plain path the kernel checks its own ranges in the flat guest window. In check mode the
    // private descriptor, inputs and output are all backed by shadow. A null record uses only the bounds field.
    if unsafe { kernel(&mut call) } == 0 {
        return Err(match call.why {
            1 => Error::Range,
            2 => Error::Alias,
            3 => Error::Float,
            _ => Error::Other,
        });
    }
    if frame[1].len != 0 {
        frame[1].expected[..20].copy_from_slice(call.last.map(u32::to_le_bytes).as_flattened());
    }
    if record != 0 {
        if check {
            let at = crate::shadow::OUT;
            out.expected.copy_from_slice(&shadow[at..at + RECORD_SIZE]);
        } else {
            mem::mark(record, if call.replaced > 0 { 32 } else { 20 });
        }
    }
    Ok(out)
}

pub fn field(base: u64, offset: usize, n: u64) -> Result<mem::Span, Error> {
    let at = base.checked_add(offset as u64).ok_or(Error::Range)?;
    if at >= WINDOW || n > WINDOW - at {
        return Err(Error::Range);
    }
    mem::span(at, n).ok_or(Error::Range)
}

pub fn merge(cx: &mut SiteCx, fz: i32, check: bool, _frame: &mut [Output]) -> Result<Output, Error> {
    let guest = cx.guest();
    let [dest, a, b] = [guest.x(0), guest.x(1), guest.x(2)];
    let mut out = Output::new(dest, RECORD_SIZE)?;
    let first = field(a, 0, 32)?;
    let second = field(b, 0, 32)?;
    let mut call = ffi::Merge { mem: window()?, out: dest, a, b, fz, why: 0, path: 0 };
    // The middle slot leaves room for either input to straddle the destination on either side.
    let mut scratch = [0u8; 160];
    if check {
        let out_at = RECORD_SIZE;
        scratch[out_at..out_at + RECORD_SIZE].copy_from_slice(&out.read());
        let mut input = |address: u64, span: mem::Span, separate: usize| {
            let at = if mem::overlaps(address, 32, dest, 32) {
                (out_at as i64 + (address as i64 - dest as i64)) as usize
            } else {
                separate
            };
            // SAFETY: the full input record was resolved and this range is inside scratch.
            unsafe {
                core::ptr::copy_nonoverlapping(span.ptr(), scratch.as_mut_ptr().add(at), RECORD_SIZE);
            }
            at as u64
        };
        call.a = input(a, first, 96);
        call.b = input(b, second, 128);
        call.out = out_at as u64;
        call.mem = scratch.as_mut_ptr();
    }
    #[cfg(test)]
    let kernel = super::tests::MERGE_KERNEL.get();
    #[cfg(not(test))]
    let kernel = ffi::bounds_sphere_800a8000;
    // SAFETY: all three complete records were resolved. Their offsets in scratch retain all output aliases.
    if unsafe { kernel(&mut call) } == 0 {
        return Err(if call.why == 6 { Error::Path } else { Error::Float });
    }
    if check {
        out.expected.copy_from_slice(&scratch[32..64]);
    } else {
        mem::mark(dest, if call.path == 1 { 32 } else { 20 });
    }
    Ok(out)
}
