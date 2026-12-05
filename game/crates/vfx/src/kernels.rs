use crate::{Site, ffi::*, layout::*, memory::*};
use native_hook::Regs;

const GRAVITY_REASONS: &[&str] = &["done", "isa", "range", "store", "alias", "constant", "value", "power"];
const ECALC_REASONS: &[&str] = &["done", "range", "store", "ring", "alias"];
const CREATE_REASONS: &[&str] = &["done", "range", "store", "alias", "shape"];
const ROW_REASONS: &[&str] = &["done", "range", "store", "alias", "fz round-up"];
const PEMIT_REASONS: &[&str] = &["done", "range", "store", "alias", "slot", "value"];
const EMISSION_REASONS: &[&str] = &["done", "range", "store", "alias", "limit", "fz round-up"];

fn answer(ok: i32, why: i32, reasons: &[&'static str]) -> Outcome {
    if ok != 0 { Ok(()) } else { Err(reasons.get(why as usize).copied().unwrap_or("unknown")) }
}
pub fn gate(site: Site, r: &Regs) -> Outcome {
    if !matches!(site, Site::CreateIndex | Site::CreateEntries) && !r.fpcr_plain() {
        return Err("fpcr");
    }
    // SAFETY: compile-time CPU features of these same C translation units.
    if matches!(site, Site::Rows1 | Site::Rows2 | Site::Pemit | Site::Gravity) && unsafe { vfx_fast_build() } == 0 {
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
    if site == Site::CreateIndex && r.x[26] != i64::from(r.w(27) as i32) as u64 {
        return Err("shape");
    }
    Ok(())
}
pub fn run(site: Site, r: &mut Regs) -> Outcome {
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
                    read,
                    writable,
                };
                if c.time & 0x7fffffff != 0x3f800000 && gravity_power_data_matches(read) == 0 {
                    return Err("constant");
                }
                let mut force = [0; 4];
                let ok = gravity_with_environment(&c, &mut force, &mut why);
                answer(ok, why, GRAVITY_REASONS)?;
                Publication::value(plus(c.module, FORCE)?, &force)?.apply();
                Ok(())
            }
            Site::Clocks | Site::LiveList => {
                let c = Clocks {
                    pass: i32::from(site == Site::LiveList),
                    emitter: e,
                    step: if site == Site::Clocks { r.v[8][0] as u32 } else { 0 },
                    flags: if site == Site::LiveList { r.w(23) } else { 0 },
                    fz,
                    read: range,
                    write: store,
                };
                let f = vfx_ecalc;
                #[cfg(test)]
                let f = crate::tests::ECALC.get().unwrap_or(f);
                let ok = f(&c, &mut why);
                answer(ok, why, ECALC_REASONS)
            }
            Site::Rows1 | Site::Rows2 => {
                let c = Rows { emitter: e, fz, read: range, write: store };
                let ok = vfx_erows(&c, &mut why);
                answer(ok, why, ROW_REASONS)
            }
            Site::CreateIndex => {
                let c = Index {
                    header: e,
                    list: r.x[21],
                    table: r.x[22],
                    count: r.w(27) as i32,
                    read: range,
                    write: store,
                };
                let ok = vfx_create_index(&c, &mut why);
                answer(ok, why, CREATE_REASONS)
            }
            Site::CreateEntries => {
                let c = Entries { owner: r.x[19], list: e, read: range, write: store };
                let ok = vfx_create_entries(&c, &mut why);
                answer(ok, why, CREATE_REASONS)
            }
            Site::Pemit => buffers(r),
            Site::Count | Site::Packet | Site::Reschedule | Site::Advance => emission(site, r),
        }
    }
}
fn buffers(r: &Regs) -> Outcome {
    let c = Pemit {
        emitter: r.x[20],
        system: r.x[21],
        set: r.x[23],
        slot: r.w(22) as i32,
        frame: r.x[31],
        fz: r.fz(),
        read: range,
        writable: output,
    };
    // SAFETY: Buffers contains only integers. The candidate owns its result until it answers.
    let mut out: Buffers = unsafe { std::mem::zeroed() };
    let mut why = 0;
    let ok = unsafe { vfx_pemit(&c, &mut out, &mut why) };
    answer(ok, why, PEMIT_REASONS)?;
    let mut writes = [const { None }; 6];
    if out.word_written != 0 {
        writes[0] = Some(Publication::value(out.word_at, &out.word)?);
    }
    for (i, copy) in out.copies.iter().enumerate() {
        if i == 1 && out.marks_written != 0 {
            writes[2] = Some(Publication::value(plus(c.emitter, MARKS)?, &out.marks)?);
        }
        if copy.n != 0 {
            writes[[1, 3, 4][i]] = Some(Publication::new(copy.to, read(copy.from, copy.n).cast(), copy.n)?);
        }
    }
    if out.block_written != 0 {
        writes[5] = Some(Publication::value(out.block_at, &out.block)?);
    }
    // SAFETY: the result and the validated guest sources remain live for every copy.
    for w in writes.into_iter().flatten() {
        unsafe { w.apply() }
    }
    Ok(())
}
fn emission(site: Site, r: &mut Regs) -> Outcome {
    let s = |i: usize| r.v[i][0] as u32;
    let pass = match site {
        Site::Count => 0,
        Site::Packet => 1,
        Site::Reschedule => 2,
        Site::Advance => 3,
        _ => unreachable!(),
    };
    let c = Emission {
        pass,
        module: if site == Site::Reschedule { r.x[22] } else { r.x[8] },
        context: r.x[23],
        frame: r.x[31],
        fz: r.fz() as u32,
        end_mode: r.w(21),
        step: if site == Site::Advance { s(1) } else { s(14) },
        clock: s(12),
        start: s(10),
        end: s(13),
        carry: s(8),
        rate: s(15),
        rate_multiplier: s(9),
        sample: s(0),
        interval_base: s(9),
        emitted: r.w(19),
        angle: [s(9), s(10), s(11)],
        translation: [s(0), s(1), s(2)],
        numeric: NUMERIC.as_ptr(),
        read,
        writable,
    };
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
                writes[0] = Some(Publication::value(plus(c.module, STARTED)?, &started)?);
            }
            writes[1] = Some(Publication::value(plus(c.module, CREDIT)?, &out.credit)?);
            r.x[19] = u64::from(out.emitted);
            for (i, value) in [(1, c.step), (8, out.carry), (11, out.increment)] {
                r.v[i] = [u64::from(value), 0]
            }
        }
        Site::Packet => {
            let p = plus(c.frame, PACKET)?;
            writes[0] = Some(Publication::value(p, &out.prefix)?);
            writes[1] = Some(Publication::value(plus(p, BASIS)?, &out.basis)?);
            writes[2] = Some(Publication::value(plus(p, ROTATION)?, &out.rows)?);
            writes[3] = Some(Publication::value(plus(p, TRANSLATION)?, &out.translation)?);
            r.x[0] = u64::from_le_bytes(out.prefix[PREFIX_EMITTER..PREFIX_EMITTER + 8].try_into().unwrap());
            r.x[1] = u64::from(c.emitted);
            r.x[2] = p;
        }
        Site::Reschedule | Site::Advance => {
            if site == Site::Reschedule {
                writes[0] = Some(Publication::value(plus(c.module, INTERVAL)?, &out.interval)?);
                writes[1] = Some(Publication::value(plus(c.module, CREDIT)?, &out.credit)?);
            }
            writes[2] = Some(Publication::value(plus(c.module, TIME)?, &out.time)?);
        }
        _ => unreachable!(),
    }
    // SAFETY: every source is in this stack frame and still holds its result.
    for w in writes.into_iter().flatten() {
        unsafe { w.apply() }
    }
    Ok(())
}
