use crate::{Error, Output, ffi, layout::*};
use game_sites::SiteCx;
use native_hook::mem;

fn window() -> Result<*mut u8, Error> {
    host_sys::mem::kernel_window(WINDOW).map(core::ptr::NonNull::as_ptr).ok_or(Error::Range)
}

pub fn model_box(cx: &mut SiteCx, fz: i32, check: bool) -> Result<Output, Error> {
    let guest = cx.guest();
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
    // SAFETY: the kernel checks the full extent of every read against the flat guest window and writes only result.
    if unsafe { ffi::bounds_model_box_80ba37a0(&call, &mut result) } == 0 {
        return Err(match result.why {
            1 => Error::Range,
            2 => Error::Alias,
            3 => Error::ClassFunction,
            4 => Error::PerVertex,
            5 => Error::Float,
            _ => Error::Other,
        });
    }
    for (i, word) in result.bounds.iter().enumerate() {
        out.expected[4 * i..4 * i + 4].copy_from_slice(&word.to_le_bytes());
    }
    if !check {
        out.store();
    }
    Ok(out)
}

pub fn bounding_sphere(cx: &mut SiteCx, fz: i32, check: bool) -> Result<Output, Error> {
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
    };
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
    // SAFETY: on the plain path the kernel checks its own ranges in the flat guest window. In check mode the
    // private descriptor, inputs and output are all backed by shadow. A null record uses only the bounds field.
    if unsafe { ffi::bounds_bsphere_800a8400(&mut call) } == 0 {
        return Err(match call.why {
            1 => Error::Range,
            2 => Error::Alias,
            3 => Error::Float,
            _ => Error::Other,
        });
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

pub fn merge(cx: &mut SiteCx, fz: i32, check: bool) -> Result<Output, Error> {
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
