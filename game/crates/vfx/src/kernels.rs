use crate::{Site, ffi::*, layout::*, memory::*};
use native_hook::Regs;
use std::sync::atomic::{AtomicU8, Ordering::Relaxed};

const GRAVITY_REASONS: &[&str] = &["done", "isa", "range", "store", "alias", "constant", "value", "power"];
const ECALC_REASONS: &[&str] = &["done", "range", "store", "ring", "alias"];
const CREATE_REASONS: &[&str] = &["done", "range", "store", "alias", "shape"];
const ROW_REASONS: &[&str] = &["done", "range", "store", "alias", "fz round-up"];
const PEMIT_REASONS: &[&str] = &["done", "range", "store", "alias", "slot", "value"];
const EMISSION_REASONS: &[&str] = &["done", "range", "store", "alias", "limit", "fz round-up"];

fn answer(ok: i32, why: i32, reasons: &[&'static str]) -> Outcome {
    if ok != 0 { Ok(()) } else { Err(reasons.get(why as usize).copied().unwrap_or("unknown")) }
}
extern "C" fn power_table_matches<const CHECK: bool>(addr: u64, table: *const std::ffi::c_void, len: u64) -> i32 {
    let current = read::<CHECK>(addr, len);
    if current.is_null() {
        return 0;
    }
    // SAFETY: the visitor supplies the Arm library object of this length; read checked the other span.
    let bytes = |p: *const std::ffi::c_void| unsafe { std::slice::from_raw_parts(p.cast::<u8>(), len as usize) };
    i32::from(bytes(current) == bytes(table))
}
pub fn gate_fp(fpcr: u64) -> Outcome {
    if fpcr & native_hook::regs::FPCR_NOT_PLAIN != 0 {
        return Err("fpcr");
    }
    // SAFETY: reads only the host FP control bits of the calling thread.
    if unsafe { vfx_host_fp_plain() } == 0 {
        return Err("mxcsr");
    }
    Ok(())
}
pub fn gate(site: Site, r: &Regs) -> Outcome {
    if !matches!(site, Site::CreateIndex | Site::CreateEntries) {
        gate_fp(r.fpcr)?;
    }
    // SAFETY: compile-time CPU features of these same C translation units.
    if site == Site::Velocity && unsafe { vfx_fast_build() } == 0 {
        return Err("isa");
    }
    if matches!(site, Site::Rows1 | Site::Rows2) && plus(r.x[20], MATRIX)? != r.x[24] {
        return Err("matrix");
    }
    if site == Site::Rows2 && r.w(23) & 1 != 0 {
        return Err("finishing");
    }
    if site == Site::Count && (r.x[8] != r.x[22] || r.v[11][0] != 0) {
        return Err("shape");
    }
    if site == Site::CreateIndex && !index_count_matches(r.x[26], r.w(27) as i32) {
        return Err("shape");
    }
    Ok(())
}
pub fn ecalc<const CHECK: bool>(site: Site, emitter: u64, step: u32, flags: u32, fz: i32) -> Outcome {
    let c = Clocks {
        pass: i32::from(site == Site::LiveList),
        emitter,
        step,
        flags,
        fz,
        read: range::<CHECK>,
        write: store::<CHECK>,
    };
    let f = vfx_ecalc;
    #[cfg(test)]
    let f = crate::tests::ECALC.get().unwrap_or(f);
    let mut why = 0;
    // SAFETY: the input mirrors the kit header and the callbacks resolve the guest ranges.
    let ok = unsafe { f(&c, &mut why) };
    answer(ok, why, ECALC_REASONS)
}
pub fn create_index<const CHECK: bool>(header: u64, list: u64, table: u64, extended_count: u64, count: i32) -> Outcome {
    if !CHECK && !index_count_matches(extended_count, count) {
        return Err("shape");
    }
    let c = Index { header, list, table, count, read: range::<CHECK>, write: store::<CHECK> };
    let mut why = 0;
    // SAFETY: the input mirrors the kit header and the callbacks resolve the guest ranges.
    let ok = unsafe { vfx_create_index(&c, &mut why) };
    answer(ok, why, CREATE_REASONS)
}
fn index_count_matches(extended: u64, count: i32) -> bool {
    extended == i64::from(count) as u64
}
pub fn create_entries<const CHECK: bool>(owner: u64, list: u64) -> Outcome {
    let c = Entries { owner, list, read: range::<CHECK>, write: store::<CHECK> };
    let mut why = 0;
    // SAFETY: the input mirrors the kit header and the callbacks resolve the guest ranges.
    let ok = unsafe { vfx_create_entries(&c, &mut why) };
    answer(ok, why, CREATE_REASONS)
}
pub fn run<const CHECK: bool>(site: Site, r: &mut Regs) -> Outcome {
    let mut why = 0;
    let e = r.x[20];
    let fz = r.fz();
    // SAFETY: repr(C) input structs mirror the kit headers. Every guest span is resolved by the callbacks.
    unsafe {
        match site {
            Site::Gravity => {
                let c = Gravity {
                    module: r.x[0],
                    context: r.x[1],
                    stack_top: r.x[31],
                    time: r.v[0][0] as u32,
                    fz: fz as u32,
                    read: read::<CHECK>,
                    writable: writable::<CHECK>,
                };
                if c.time & 0x7fffffff != 0x3f800000 && gravity_visit_power_data(power_table_matches::<CHECK>) == 0 {
                    return Err("constant");
                }
                let mut force = [0; 4];
                let ok = gravity_with_environment(&c, &mut force, &mut why);
                answer(ok, why, GRAVITY_REASONS)?;
                Publication::value::<CHECK, _>(plus(c.module, FORCE)?, &force)?.apply();
                Ok(())
            }
            Site::Clocks => ecalc::<CHECK>(site, e, r.v[8][0] as u32, 0, fz),
            Site::LiveList => ecalc::<CHECK>(site, e, 0, r.w(23), fz),
            Site::Rows1 | Site::Rows2 => {
                let c = Rows { emitter: e, fz, read: range::<CHECK>, write: store::<CHECK> };
                let ok = vfx_erows(&c, &mut why);
                answer(ok, why, ROW_REASONS)
            }
            Site::CreateIndex => create_index::<CHECK>(e, r.x[21], r.x[22], r.x[26], r.w(27) as i32),
            Site::CreateEntries => create_entries::<CHECK>(r.x[19], e),
            Site::Velocity => velocity::<CHECK>(r),
            Site::Pemit => buffers::<CHECK>(r),
            Site::Count | Site::Packet | Site::Reschedule | Site::Advance => emission::<CHECK>(site, r),
        }
    }
}
fn buffers<const CHECK: bool>(r: &Regs) -> Outcome {
    let c = Pemit {
        emitter: r.x[20],
        system: r.x[21],
        set: r.x[23],
        slot: r.w(22) as i32,
        frame: r.x[31],
        fz: r.fz(),
        read: range::<CHECK>,
        writable: output::<CHECK>,
    };
    // SAFETY: Buffers contains only integers. The candidate owns its result until it answers.
    let mut out: Buffers = unsafe { std::mem::zeroed() };
    let mut why = 0;
    let ok = unsafe { vfx_pemit(&c, &mut out, &mut why) };
    answer(ok, why, PEMIT_REASONS)?;
    let mut writes = [const { None }; 6];
    if out.word_written != 0 {
        writes[0] = Some(Publication::value::<CHECK, _>(out.word_at, &out.word)?);
    }
    for (i, copy) in out.copies.iter().enumerate() {
        if i == 1 && out.marks_written != 0 {
            writes[2] = Some(Publication::value::<CHECK, _>(plus(c.emitter, MARKS)?, &out.marks)?);
        }
        if copy.n != 0 {
            writes[[1, 3, 4][i]] =
                Some(Publication::new::<CHECK>(copy.to, read::<CHECK>(copy.from, copy.n).cast(), copy.n)?);
        }
    }
    if out.block_written != 0 {
        writes[5] = Some(Publication::value::<CHECK, _>(out.block_at, &out.block)?);
    }
    // SAFETY: the result and the validated guest sources remain live for every copy.
    for w in writes.into_iter().flatten() {
        unsafe { w.apply() }
    }
    Ok(())
}
fn emission<const CHECK: bool>(site: Site, r: &mut Regs) -> Outcome {
    let s = |i: usize| r.v[i][0] as u32;
    let pass = match site {
        Site::Count => 0,
        Site::Packet => 1,
        Site::Reschedule => 2,
        Site::Advance => 3,
        _ => unreachable!(),
    };
    let mut c = Emission {
        pass,
        fz: r.fz() as u32,
        read: read::<CHECK>,
        writable: writable::<CHECK>,
        numeric: NUMERIC.as_ptr(),
        module: 0,
        context: 0,
        frame: 0,
        end_mode: 0,
        step: 0,
        clock: 0,
        start: 0,
        end: 0,
        carry: 0,
        rate: 0,
        rate_multiplier: 0,
        sample: 0,
        interval_base: 0,
        emitted: 0,
        angle: [0; 3],
        translation: [0; 3],
    };
    if site == Site::Packet {
        c.frame = r.x[31];
        c.context = r.x[23];
        c.emitted = r.w(19);
        c.angle = [s(9), s(10), s(11)];
        c.translation = [s(0), s(1), s(2)];
    } else {
        // The guest captured these values before a generator or submission call.
        // User code in either call can change the original memory.
        c.end_mode = r.w(21);
        c.clock = s(12);
        c.end = s(13);
        c.carry = s(8);
        c.step = if site == Site::Advance { s(1) } else { s(14) };
        c.module = if site == Site::Reschedule { r.x[22] } else { r.x[8] };
        if site == Site::Count {
            c.start = s(10);
            c.rate = s(15);
            c.rate_multiplier = s(9);
            c.sample = s(0);
        } else if site == Site::Reschedule {
            c.context = r.x[23];
            c.emitted = r.w(19);
            c.interval_base = s(9);
            c.sample = s(0);
        }
    }
    // SAFETY: Schedule contains only integer fields. Guest output is committed only on success.
    let mut out: Schedule = unsafe { std::mem::zeroed() };
    let mut why = 0;
    let ok = unsafe { vfx_emission(&c, &mut out, &mut why) };
    answer(ok, why, EMISSION_REASONS)?;
    let started = 1u8;
    let mut writes = [const { None }; 4];
    match site {
        Site::Count => {
            if out.started != 0 {
                writes[0] = Some(Publication::value::<CHECK, _>(plus(c.module, STARTED)?, &started)?);
            }
            writes[1] = Some(Publication::value::<CHECK, _>(plus(c.module, CREDIT)?, &out.credit)?);
            r.x[19] = u64::from(out.emitted);
            for (i, value) in [(1, c.step), (8, out.carry), (11, out.increment)] {
                r.v[i] = [u64::from(value), 0]
            }
        }
        Site::Packet => {
            let p = plus(c.frame, PACKET)?;
            writes[0] = Some(Publication::value::<CHECK, _>(p, &out.prefix)?);
            writes[1] = Some(Publication::value::<CHECK, _>(plus(p, BASIS)?, &out.basis)?);
            writes[2] = Some(Publication::value::<CHECK, _>(plus(p, ROTATION)?, &out.rows)?);
            writes[3] = Some(Publication::value::<CHECK, _>(plus(p, TRANSLATION)?, &out.translation)?);
            r.x[0] = u64::from_le_bytes(out.prefix[PREFIX_EMITTER..PREFIX_EMITTER + 8].try_into().unwrap());
            r.x[1] = u64::from(c.emitted);
            r.x[2] = p;
        }
        Site::Reschedule | Site::Advance => {
            if site == Site::Reschedule {
                writes[0] = Some(Publication::value::<CHECK, _>(plus(c.module, INTERVAL)?, &out.interval)?);
                writes[1] = Some(Publication::value::<CHECK, _>(plus(c.module, CREDIT)?, &out.credit)?);
            }
            writes[2] = Some(Publication::value::<CHECK, _>(plus(c.module, TIME)?, &out.time)?);
        }
        _ => unreachable!(),
    }
    // SAFETY: every source is in this stack frame and still holds its result.
    for w in writes.into_iter().flatten() {
        unsafe { w.apply() }
    }
    Ok(())
}
// Whether no ExeFS patch covers the velocity basis: 0 not yet known, 1 stock, 2 patched or unknown. The build's patches
// are applied after the hooks are installed and before the guest's first instruction, and stay as they are for the
// image, so the first velocity call works it out once (the host's answer takes a lock) and installation forgets it.
static STOCK_BASIS: AtomicU8 = AtomicU8::new(0);
pub fn forget_basis() {
    STOCK_BASIS.store(0, Relaxed);
}
fn stock_basis() -> u32 {
    match STOCK_BASIS.load(Relaxed) {
        1 => 1,
        2 => 0,
        _ => {
            let stock = host_sys::info::exefs_overlaps(&VELOCITY_BASIS) == Some(false);
            STOCK_BASIS.store(if stock { 1 } else { 2 }, Relaxed);
            u32::from(stock)
        }
    }
}
fn velocity<const CHECK: bool>(r: &Regs) -> Outcome {
    let c = VelocityCall {
        module: r.x[0],
        particle_context: r.x[1],
        emission: r.x[2],
        stack_top: plus(r.x[31], VELOCITY_FRAME)?,
        flush_to_zero: r.fz() as u32,
        stock_basis: stock_basis(),
        read: read::<CHECK>,
        writable: writable::<CHECK>,
    };
    let mut out = VelocityResult::default();
    let mut why = 0;
    // SAFETY: the checked resolvers and result live for this call.
    let ok = unsafe { vfx_velocity(&c, &mut out, &mut why) };
    answer(ok, why, &["done", "isa", "range", "alias", "constant", "generator", "value", "store"])?;
    if out.continue_emission != 1 {
        return Err("value");
    }
    let bounds = [out.lowest, out.highest];
    let writes = [
        Some(Publication::value::<CHECK, _>(out.random_at, &out.random_state)?),
        (out.velocity_at != 0).then(|| Publication::value::<CHECK, _>(out.velocity_at, &out.velocity)).transpose()?,
        (out.bounds_at != 0).then(|| Publication::value::<CHECK, _>(out.bounds_at, &bounds)).transpose()?,
    ];
    for w in writes.into_iter().flatten() {
        // SAFETY: all three sources remain in this frame until the last copy.
        unsafe { w.apply() }
    }
    Ok(())
}
