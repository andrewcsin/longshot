use super::*;
use game_sites::{Handler, SiteId};
use host_sys::{Ctx, fake};
use layout::{INTERVAL, MASK, MATRIX, NUMERIC, PRIMARY};

type ClocksKernel = unsafe extern "C" fn(&ffi::Clocks, &mut i32) -> i32;
thread_local! {
    pub(super) static ECALC: Cell<Option<ClocksKernel>> = const { Cell::new(None) };
    // Whether a V3 piece runs its plain kernels on a baseline build (Piece::answers_here): on, but where a test asks
    // what the game's baseline build does.
    pub(super) static PLAIN: Cell<bool> = const { Cell::new(true) };
}
static SERIAL: std::sync::Mutex<()> = std::sync::Mutex::new(());
const BASE: u64 = 1 << 36;
const LIMIT: u64 = 1 << 39;
// The counts with this thread's own table added in: a test's calls run on its thread.
fn total(piece: usize, what: usize) -> i64 {
    flush();
    STATS.get(piece, what)
}
fn reset_stats() {
    LOCAL.with_borrow_mut(Local::reset);
    STATS.reset();
}
fn locked() -> std::sync::MutexGuard<'static, ()> {
    SERIAL.lock().unwrap_or_else(|e| e.into_inner())
}
fn fast() -> bool {
    // SAFETY: reports the flags used to build the C units.
    unsafe { ffi::vfx_fast_build() != 0 }
}

unsafe extern "C" fn missing_stores(_: &ffi::Clocks, why: &mut i32) -> i32 {
    *why = 0;
    1
}
fn run(name: &str, c: &mut Ctx) -> i32 {
    // Exercise the numerical path even when installation is gated on this build.
    let m = mode(false);
    let f = PIECES
        .iter()
        .find_map(|p| {
            p.heads
                .iter()
                .find(|(s, _, _)| *s == name)
                .map(|&(_, native, check)| if m == Mode::Check { check } else { native })
                .or_else(|| p.ends.iter().find(|(s, _)| *s == name).map(|&(_, f)| f))
        })
        .unwrap_or(left);
    // The callback uses the guest context only. An unwired site has no generated ID.
    let id = SiteId::by_name(name).unwrap_or_else(|| SiteId::by_name("vfx.createIndex").unwrap());
    Handler::Fn(f).run_for_test(id, c)
}
fn fixture(base: u64) -> Ctx {
    fake::reset();
    // The build whose site table places the wired particle sites.
    fake::set_build("test", "e0f3ccfaf50065ae4ea01eb5aeb13b1a45da3348");
    // A build that patches nothing, asked afresh.
    host_sys::info::set_exefs_writes(Some(vec![]));
    forget_stock();
    fake::map(base, 0x8000);
    let mut c = Ctx::zeroed();
    c.x[0] = base;
    c.x[1] = base + 0x2000;
    c.x[19] = base + 0x2000;
    c.x[20] = base;
    c.x[21] = base + 0x3000;
    c.x[22] = base + 0x4000;
    c.x[23] = base + 0x5000;
    c.x[24] = base + MATRIX;
    c.x[31] = base + 0x7000;
    c.vreg[0][0] = u64::from(1.0f32.to_bits());
    c.fpcr = 1 << 24;
    c.fpsr = 1 << 27;
    c
}
fn at_site(name: &str, base: u64) -> Ctx {
    let mut c = fixture(base);
    match name {
        "vfx.velocity" => {
            c.x[2] = base + 0x3000;
            for off in [0x30, 0x38, 0x40, 0x48, 0x50, 0x58, 0x68] {
                fake::write_u64(base + off, base + 0x1100 + off * 4);
            }
            fake::write_u32(base + layout::VELOCITY_TYPE, 3);
            fake::write_u64(c.x[1] + layout::VELOCITY_RECORD, base + 0x4000);
            fake::write_u64(c.x[2] + 8, base + 0x5000);
            fake::write_u64(c.x[2] + layout::VELOCITY_GENERATOR, base + 0x6000);
            fake::write_u64(base + 0x6000, layout::VELOCITY_GENERATOR_TABLE);
            fake::write_u32(base + 0x6008, 47);
            fake::map(layout::VELOCITY_GENERATOR_TABLE + 0x20, 16);
            fake::write_u64(layout::VELOCITY_GENERATOR_TABLE + 0x20, layout::VELOCITY_UNIT_METHOD);
            fake::write_u64(layout::VELOCITY_GENERATOR_TABLE + 0x28, layout::VELOCITY_SIGNED_METHOD);
        }
        "vfx.gravity" => {
            fake::write(base + layout::FORCE, &[71; 16]);
            for offset in [0x30, 0x38, 0x40] {
                fake::write_u64(base + offset, base + 0x1700)
            }
        }
        "vfx.rows1" | "vfx.rows2" | "vfx.packet" => {
            fake::write(base + layout::ROWS, &[19; 64]);
            for offset in [0x530, 0x538, 0x540, 0x558, 0x560] {
                fake::write_u64(base + offset, base + 0x1700)
            }
            fake::map(NUMERIC[0], 16);
            for cell in &NUMERIC[..2] {
                fake::write_u64(*cell, base + 0x1800)
            }
            for (i, a) in NUMERIC[2..].iter().enumerate() {
                fake::map(*a, if i < 2 { 8 } else { 16 })
            }
        }
        "vfx.createIndex" => {
            c.x[26] = 1;
            c.x[27] = 1;
            fake::write_u64(c.x[20], base + 0x6000);
            one_item(c.x[21], base);
        }
        "vfx.createEntries" => {
            fake::write_u64(c.x[19] + layout::ENTRY_TABLE, base + 0x4000);
            fake::write_u32(c.x[19] + layout::ENTRY_CAPACITY, 1);
            one_item(c.x[20], base);
        }
        "vfx.pemit" => {
            fake::write(base + layout::FLAG[0], &[1]);
            fake::write_u64(base + layout::WORD_AT, base + 0x6000);
            fake::write_u32(base + 0xe8, 79);
        }
        "vfx.liveList" => {
            fake::write_u32(base + layout::FIRST, u32::MAX);
            fake::write_u64(base + layout::LIST, base + 0x4000);
            fake::write_u32(base + layout::CLEAR_COUNT, 1);
            fake::write(base + 0x4000, &[41; 16]);
        }
        "vfx.count" | "vfx.advance" => {
            c.x[8] = base;
            c.x[22] = base;
            fake::write_u32(base + INTERVAL, 1.0f32.to_bits())
        }
        "vfx.reschedule" => fake::write_u64(c.x[23] + 8, base + 0x1700),
        _ => {}
    }
    c
}
fn one_item(list: u64, base: u64) {
    let slot = base + 0x700;
    let item = base + 0x800;
    fake::write_u64(list, slot);
    fake::write_u32(list + layout::ITEMS, 1);
    fake::write_u32(list + layout::STRIDE, 8);
    fake::write_u64(slot, item);
    fake::write_u64(item, 37);
}
#[test]
fn callbacks_and_comparison_on_high_guest_memory() {
    let _guard = locked();
    fake::reset();
    fake::set_switch("HOS_NATIVE_VFX", "0");
    MODE.store(u8::MAX, Relaxed);
    assert!(callbacks().is_empty());
    fake::set_switch("HOS_NATIVE_VFX", "1");
    MODE.store(u8::MAX, Relaxed);
    let installed = callbacks();
    for piece in &PIECES {
        for &(name, _, _) in piece.heads {
            // (every piece, whatever the kernels' level: a V3 piece without them declines)
            assert_eq!(installed.iter().any(|(s, _)| *s == name), SiteId::by_name(name).is_some(), "{name}");
        }
    }
    reset_stats();
    for (base, fpcr) in [(BASE, 0), (LIMIT - 0x8000, 1 << 24)] {
        for (piece_index, piece) in PIECES.iter().enumerate() {
            for &(name, _, _) in piece.heads {
                let mut c = at_site(name, base);
                c.fpcr = fpcr;
                MODE.store(Mode::On as u8, Relaxed);
                let answered = name != "vfx.velocity" || fast();
                assert_eq!(run(name, &mut c), i32::from(answered), "{name}");
                assert_eq!(c.fpsr, 1 << 27);
                let expected = fake::read(base, 0x8000);
                let expected_x = c.x;
                let expected_v = c.vreg;
                c = at_site(name, base);
                c.fpcr = fpcr;
                MODE.store(Mode::Check as u8, Relaxed);
                let before = fake::read(base, 0x8000);
                let compared = total(piece_index, COMPARE);
                let compares = answered && name != "vfx.gravity";
                if name == "vfx.gravity" {
                    // Unwired: no table places its site, so its comparison stands aside (`lift`), the routine untouched.
                    assert_eq!(run(name, &mut c), 0);
                    assert_eq!(fake::read(base, 0x8000), before, "{name} wrote during check");
                } else {
                    assert_eq!(run(name, &mut c), 0);
                    assert_eq!(fake::read(base, 0x8000), before, "{name} wrote during check");
                    fake::write(base, &expected);
                    c.x = expected_x;
                    c.vreg = expected_v;
                    let tail = match name {
                        "vfx.rows1" | "vfx.rows2" => "vfx.rowsEnd".into(),
                        "vfx.advance" | "vfx.reschedule" => "vfx.timeEnd".into(),
                        _ => format!("{name}End"),
                    };
                    run(&tail, &mut c);
                    run(&tail, &mut c); // no outstanding call on this path
                }
                assert_eq!(total(piece_index, COMPARE), compared + i64::from(compares), "{name}");
                assert_eq!(total(piece_index, MISMATCH), 0, "{name}");
            }
        }
    }
    reset_stats();
    MODE.store(Mode::On as u8, Relaxed);
    let base = 1 << 36;
    let mut c = fixture(base);
    fake::set_ab("HOS_NATIVE_VFX", Some(0));
    assert_eq!(run("vfx.clocks", &mut c), 0);
    fake::set_ab("HOS_NATIVE_VFX", Some(1));
    assert_eq!(run("vfx.clocks", &mut c), 1);
    fake::set_image_span(base + PRIMARY, base + PRIMARY + 4);
    assert_eq!(run("vfx.clocks", &mut c), 0);
    assert_eq!(total(2, REASONS.iter().position(|&s| s == "image").unwrap()), 1);
    fake::set_image_span(0, 0);
    fake::set_switch("HOS_NATIVE_VFX", "check");
    MODE.store(u8::MAX, Relaxed);
    let checking = callbacks();
    // The unwired pieces with a site of their own once: no site row, no callback in either mode.
    for name in ["vfx.gravity", "vfx.pemit", "vfx.pemitEnd", "vfx.pemitReturn"] {
        assert!(SiteId::by_name(name).is_none(), "{name}");
        assert!(!installed.iter().chain(&checking).any(|(s, _)| *s == name), "{name}");
    }
    for name in ["vfx.velocityEnd", "vfx.velocityReturn"] {
        assert!(!installed.iter().any(|(s, _)| *s == name));
        assert_eq!(checking.iter().any(|(s, _)| *s == name), SiteId::by_name(name).is_some(), "{name}");
    }
    fake::write_u64(base + MASK, u64::MAX);
    ECALC.set(Some(missing_stores));
    assert_eq!(run("vfx.clocks", &mut c), 0);
    assert_eq!(fake::read(base + MASK, 8), [255; 8]);
    fake::write_u64(base + MASK, 0); // The translated pass clears this field.
    run("vfx.clocksEnd", &mut c);
    ECALC.set(None);
    assert_eq!(total(2, MISMATCH), 1);
    assert_eq!(total(2, COMPARE), 1);
    run("vfx.clocks", &mut c);
    run("vfx.clocks", &mut c);
    run("vfx.clocksEnd", &mut c);
    assert_eq!(total(2, OPEN), 1);
    assert_eq!(total(2, MISMATCH), 1);
    end();
    assert!(fake::log_lines().iter().any(|(_, l)| l.contains("vfx declines ecalc") && l.contains("image")));
    for piece in &PIECES {
        let prefix = format!("vfx {} answered", piece.name);
        assert!(fake::log_lines().iter().any(|(_, l)| l.starts_with(&prefix)));
    }
}
fn declined(name: &str, why: &str, prepare: impl FnOnce(&mut Ctx)) {
    let mut c = at_site(name, BASE);
    MODE.store(Mode::On as u8, Relaxed);
    prepare(&mut c);
    let old = fake::read(BASE, 0x8000);
    let regs = (c.x, c.vreg, c.fpcr, c.fpsr, c.n, c.z, c.c, c.v);
    let marks = fake::marks();
    let piece = PIECES.iter().position(|p| p.heads.iter().any(|(n, _, _)| *n == name)).unwrap();
    let reason = REASONS.iter().position(|s| *s == why).unwrap();
    let before = total(piece, reason);
    assert_eq!(run(name, &mut c), 0, "{name} should decline {why}");
    assert_eq!(total(piece, reason), before + 1, "{name} decline reason {why}");
    assert_eq!(regs, (c.x, c.vreg, c.fpcr, c.fpsr, c.n, c.z, c.c, c.v));
    assert_eq!(old, fake::read(BASE, 0x8000));
    assert_eq!(marks, fake::marks());
}

#[test]
fn gravity_declines_and_guest_flush_control() {
    let _guard = locked();
    let name = "vfx.gravity";
    declined(name, "fpcr", |c| c.fpcr = 1 << 22);
    declined(name, "range", |c| c.x[31] = 8);
    declined(name, "store", |c| c.x[0] = LIMIT - 0x200);
    declined(name, "image", |_| fake::set_image_span(BASE + layout::FORCE, BASE + layout::FORCE + 1));
    declined(name, "alias", |c| c.x[31] = BASE + 512);
    declined(name, "constant", |c| c.vreg[0][0] = 2.0f32.to_bits().into());
    extern "C" fn install(a: u64, p: *const std::ffi::c_void, n: u64) -> i32 {
        fake::map(a, n as usize);
        // SAFETY: the visitor supplies a licensed library object of exactly n bytes.
        fake::write(a, unsafe { std::slice::from_raw_parts(p.cast(), n as usize) });
        1
    }
    declined(name, "power", |c| {
        // SAFETY: install copies only the supplied reference table bounds.
        unsafe {
            ffi::gravity_visit_power_data(install);
        }
        c.fpcr = 0;
        fake::write_u32(BASE + 0x1700, 1); // Subnormal base on the ordinary power path.
        c.vreg[0][0] = 2.0f32.to_bits().into();
    });
    declined(name, "value", |c| {
        // SAFETY: the visitor copies only the supplied licensed library entries.
        unsafe {
            ffi::gravity_visit_power_data(install);
        }
        c.vreg[0][0] = (1.0f32.to_bits() - 1).into();
        fake::write_u32(BASE + 0x1700, f32::MIN_POSITIVE.to_bits());
        fake::write_u64(BASE + 0x38, BASE + 0x1780);
        fake::write_u32(BASE + 0x1780, 100.0f32.to_bits());
        fake::write_u64(BASE + 0x40, BASE + 0x1790);
        fake::write_u32(BASE + 0x1790, 1.0f32.to_bits());
    });
    for fz in [false, true] {
        let mut c = at_site(name, BASE);
        c.fpcr = if fz { 1 << 24 } else { 0 };
        fake::write_u32(BASE + 0x1700, 1);
        assert_eq!(run(name, &mut c), 1);
        assert_eq!(fake::read(BASE + layout::FORCE, 4), 1u32.to_le_bytes()); // unit-time shortcut preserves the input bits
        fake::write_u64(BASE + 0x38, BASE + 0x1780);
        fake::write_u32(BASE + 0x1780, 100.0f32.to_bits());
        assert_eq!(run(name, &mut c), 1);
        assert_eq!(fake::read(BASE + layout::FORCE + 4, 4), u32::from(!fz).to_le_bytes());
    }
}

fn rotation_inputs() {
    for (i, offset) in [0x530, 0x538, 0x540, 0x558, 0x560].into_iter().enumerate() {
        fake::write_u64(BASE + offset, BASE + 0x1700 + i as u64 * 0x40);
    }
    fake::write_u32(BASE + 0x1740, f32::MIN_POSITIVE.to_bits());
    fake::write_u32(BASE + 0x548, (-2.0f32.powi(-75)).to_bits());
    fake::write_u32(BASE + 0x1780, 2.0f32.powi(-75).to_bits());
}
#[test]
fn rows_declines_and_flush_boundary() {
    let _guard = locked();
    let name = "vfx.rows2";
    declined(name, "fpcr", |c| c.fpcr = 1 << 25);
    declined(name, "matrix", |c| c.x[24] += 1);
    declined(name, "finishing", |c| c.x[23] |= 1);
    declined(name, "range", |c| {
        c.x[20] = LIMIT - 4;
        c.x[24] = c.x[20] + MATRIX;
    });
    declined(name, "alias", |_| fake::write_u64(BASE + 0x538, BASE + layout::ROWS));
    declined(name, "image", |_| fake::set_image_span(BASE + layout::ROWS, BASE + layout::ROWS + 1));
    declined(name, "fz round-up", |_| rotation_inputs());
    let mut c = at_site(name, BASE);
    rotation_inputs();
    c.fpcr = 0;
    assert_eq!(run(name, &mut c), 1);
}

#[test]
fn buffers_decline_before_publication() {
    let _guard = locked();
    let name = "vfx.pemit";
    declined(name, "fpcr", |c| c.fpcr = 1 << 22);
    declined(name, "alias", |_| fake::write_u64(BASE + layout::WORD_AT, BASE + 0x100));
    // A time word inside the source bytes of a later copy, feeding only that copy: answered, the word stored before
    // the copy reads it.
    let source = BASE + 0x6000;
    let time_word = |c: &mut Ctx| {
        c.x[22] = 0;
        fake::write_u64(BASE + 0x128, source);
        fake::write_u64(BASE + layout::WORD_AT, source + 4);
        fake::write_u32(source + 4, 17);
        fake::write_u32(BASE + layout::DIRTY_END, 16);
        fake::write_u64(BASE + layout::BUFFER[0], BASE + 0x6100);
    };
    let mut c = at_site(name, BASE);
    time_word(&mut c);
    MODE.store(Mode::On as u8, Relaxed);
    assert_eq!(run(name, &mut c), 1);
    let word = fake::read(source + 4, 4);
    assert_eq!(fake::read(BASE + 0x6100, 16), fake::read(source, 16));
    // Check mode builds the copy's payload with the new word; the game's stores are made here by hand.
    let mut c = at_site(name, BASE);
    time_word(&mut c);
    MODE.store(Mode::Check as u8, Relaxed);
    let (compared, mismatched) = (total(1, COMPARE), total(1, MISMATCH));
    assert_eq!(run(name, &mut c), 0);
    fake::write(source + 4, &word);
    let payload = fake::read(source, 16);
    fake::write(BASE + 0x6100, &payload);
    run("vfx.pemitEnd", &mut c);
    assert_eq!((total(1, COMPARE), total(1, MISMATCH)), (compared + 1, mismatched));
    declined(name, "slot", |c| {
        fake::write_u32(BASE + layout::MODE, 1);
        fake::write(BASE + layout::FLAG[1], &[1]);
        c.x[22] = 3;
    });
    declined(name, "image", |_| fake::set_image_span(BASE + 0x6000, BASE + 0x6001));
    declined(name, "store", |_| {
        fake::map(LIMIT - 2, 8);
        fake::write_u64(BASE + layout::WORD_AT, LIMIT - 2);
    });
    declined(name, "range", |_| {
        fake::map(LIMIT - 2, 8);
        fake::write_u64(BASE + 0x128, LIMIT - 2);
        fake::write_u64(BASE + layout::BUFFER[0], BASE + 0x6100);
        fake::write_u32(BASE + layout::DIRTY_END, 4);
    });
    fn draw(c: &mut Ctx) {
        *c = at_site("vfx.rows1", BASE);
        rotation_inputs();
        c.x[22] = 0;
        fake::write(BASE + layout::FLAG[3], &[1]);
        fake::write_u64(BASE + layout::BUFFER[3], BASE + 0x6400);
    }
    declined(name, "value", draw);
    let mut c = fixture(BASE);
    draw(&mut c);
    c.fpcr = 0;
    assert_eq!(run(name, &mut c), 1);
}

#[test]
fn clocks_list_and_window_declines() {
    let _guard = locked();
    declined("vfx.clocks", "fpcr", |c| c.fpcr = 1 << 23);
    declined("vfx.clocks", "range", |c| {
        fake::map(LIMIT - 8, 512);
        c.x[20] = LIMIT - 8;
    });
    declined("vfx.clocks", "range", |c| c.x[20] = u64::MAX - 1);
    declined("vfx.liveList", "ring", |_| fake::write_u32(BASE + layout::CLEAR_COUNT, u32::MAX));
    declined("vfx.liveList", "alias", |_| fake::write_u64(BASE + layout::LIST, BASE));
    declined("vfx.liveList", "store", |_| fake::write_u64(BASE + layout::LIST, LIMIT - 2));
    declined("vfx.liveList", "check span", |_| {
        MODE.store(Mode::Check as u8, Relaxed);
        fake::write_u32(BASE + layout::CLEAR_COUNT, 1 << 23);
    });
    declined("vfx.clocks", "check range", |c| {
        MODE.store(Mode::Check as u8, Relaxed);
        c.x[20] = u64::MAX;
    });
    for fz in [false, true] {
        let mut c = at_site("vfx.clocks", BASE);
        c.fpcr = u64::from(fz) << 24;
        c.vreg[8][0] = 1;
        MODE.store(Mode::On as u8, Relaxed);
        assert_eq!(run("vfx.clocks", &mut c), 1);
        assert_eq!(fake::read(BASE + PRIMARY, 4), u32::from(!fz).to_le_bytes());
    }
}

#[test]
fn creation_declines_preserve_the_tables() {
    let _guard = locked();
    declined("vfx.createIndex", "shape", |c| c.x[26] = 2);
    declined("vfx.createIndex", "range", |c| c.x[21] = LIMIT - 4);
    declined("vfx.createIndex", "alias", |c| c.x[22] = c.x[21]);
    declined("vfx.createIndex", "image", |c| fake::set_image_span(c.x[22], c.x[22] + 1));
    declined("vfx.createEntries", "shape", |_| fake::write_u32(BASE + 0x2000 + layout::ENTRY_KEPT, 2));
    declined("vfx.createEntries", "store", |_| fake::write_u64(BASE + 0x2000 + layout::ENTRY_TABLE, LIMIT - 8));
    declined("vfx.createEntries", "range", |c| c.x[20] = LIMIT - 8);
}

#[test]
fn creation_reads_only_pages_the_routine_reads() {
    let _guard = locked();
    // The header's word alone on its page and every key zero: the routine never reads the word.
    let apart = |c: &mut Ctx| {
        c.x[20] = BASE + 0x5000;
        fake::write_u64(BASE + 0x5000, BASE + 0x6000);
    };
    declined("vfx.createIndex", "page", |c| {
        apart(c);
        fake::write_u64(BASE + 0x800, 0);
    });
    // A key kept: the routine reads the word to store the index.
    let mut c = at_site("vfx.createIndex", BASE);
    apart(&mut c);
    MODE.store(Mode::On as u8, Relaxed);
    assert_eq!(run("vfx.createIndex", &mut c), 1);
    assert_eq!(fake::read(BASE + 0x4000, 8), 37u64.to_le_bytes());
    assert_eq!(fake::read(BASE + 0x6000, 2), [0, 0]);
    // The owner's table address at the end of a page, its counts on the next: answered, field by field.
    for key in [0, 37] {
        let mut c = at_site("vfx.createEntries", BASE);
        let owner = BASE + 0x2fa0;
        c.x[19] = owner;
        fake::write_u64(owner + layout::ENTRY_TABLE, BASE + 0x4000);
        fake::write_u32(owner + layout::ENTRY_CAPACITY, 1);
        fake::write_u64(BASE + 0x800, key);
        MODE.store(Mode::On as u8, Relaxed);
        assert_eq!(run("vfx.createEntries", &mut c), 1);
        assert_eq!(fake::read(owner + layout::ENTRY_READY, 2), [1, 0]);
        assert_eq!(fake::read(owner + layout::ENTRY_KEPT, 4), u32::from(key != 0).to_le_bytes());
        assert_eq!(fake::read(BASE + 0x4000, 8), key.to_le_bytes());
    }
}

#[test]
fn emission_declines_and_flush_boundary() {
    let _guard = locked();
    let name = "vfx.count";
    declined(name, "fpcr", |c| c.fpcr = 1 << 22);
    declined(name, "shape", |c| c.x[22] += 8);
    declined(name, "shape", |c| c.vreg[11][0] = 1);
    declined(name, "range", |c| {
        c.x[8] = LIMIT - 8;
        c.x[22] = c.x[8];
    });
    declined(name, "limit", |_| fake::write_u32(BASE + layout::TIME, 4097.0f32.to_bits()));
    declined(name, "image", |_| fake::set_image_span(BASE + layout::CREDIT, BASE + layout::CREDIT + 1));
    declined("vfx.packet", "alias", |c| c.x[23] = c.x[31] + layout::PACKET);
    declined("vfx.advance", "store", |c| c.x[8] = LIMIT - layout::TIME - 2);
    let boundary = |c: &mut Ctx| {
        c.vreg[15][0] = f32::MIN_POSITIVE.to_bits().into();
        c.vreg[9][0] = 0x3f7fffff;
    };
    declined(name, "fz round-up", boundary);
    let mut c = at_site(name, BASE);
    boundary(&mut c);
    c.fpcr = 0;
    assert_eq!(run(name, &mut c), 1);
}

#[test]
fn check_detects_missing_rotation_creation_and_velocity_writes() {
    let _guard = locked();
    for (site, head, tail, omitted, size) in [
        (Site::Rows1, "vfx.rows1", "vfx.rowsEnd", layout::ROWS, 64),
        (Site::Rows2, "vfx.rows2", "vfx.rowsEnd", layout::MATRIX_COPY, 64),
        (Site::CreateIndex, "vfx.createIndex", "vfx.createIndexEnd", 0x4000, 16),
        (Site::CreateEntries, "vfx.createEntries", "vfx.createEntriesEnd", 0x4000, 16),
        (Site::Velocity, "vfx.velocity", "vfx.velocityEnd", 0x6000 + layout::VELOCITY_STATE, 16),
    ] {
        if site == Site::Velocity && !fast() {
            continue;
        }
        let mut c = at_site(head, BASE);
        let old = vec![0x55; size];
        fake::write(BASE + omitted, &old);
        MODE.store(Mode::On as u8, Relaxed);
        assert_eq!(run(head, &mut c), 1);
        let published = fake::read(BASE, 0x8000);
        assert_ne!(fake::read(BASE + omitted, size), old, "{head} must write the chosen region");

        let mut c = at_site(head, BASE);
        fake::write(BASE + omitted, &old);
        MODE.store(Mode::Check as u8, Relaxed);
        run(head, &mut c);
        fake::write(BASE, &published);
        fake::write(BASE + omitted, &old);
        let before = total(site.piece(), MISMATCH);
        run(tail, &mut c);
        assert_eq!(total(site.piece(), MISMATCH), before + 1, "{head}");
    }
}

#[test]
fn check_detects_live_register_status_and_publication_faults() {
    let _guard = locked();
    for (head, tail, x, v) in [
        ("vfx.count", "vfx.countEnd", Some(19), None),
        ("vfx.count", "vfx.countEnd", None, Some(1)),
        ("vfx.count", "vfx.countEnd", None, Some(8)),
        ("vfx.count", "vfx.countEnd", None, Some(11)),
        ("vfx.packet", "vfx.packetEnd", Some(0), None),
        ("vfx.packet", "vfx.packetEnd", Some(1), None),
        ("vfx.packet", "vfx.packetEnd", Some(2), None),
        ("vfx.advance", "vfx.timeEnd", None, None),
        ("vfx.reschedule", "vfx.timeEnd", None, None),
    ] {
        let mut c = at_site(head, BASE);
        MODE.store(Mode::On as u8, Relaxed);
        assert_eq!(run(head, &mut c), 1);
        let (xs, vs, mem) = (c.x, c.vreg, fake::read(BASE, 0x8000));
        let mut c = at_site(head, BASE);
        MODE.store(Mode::Check as u8, Relaxed);
        run(head, &mut c);
        fake::write(BASE, &mem);
        c.x = xs;
        c.vreg = vs;
        if let Some(i) = x {
            c.x[i] ^= 1;
        } else if let Some(i) = v {
            c.vreg[i][1] ^= 1;
        } else if head == "vfx.advance" {
            c.fpsr ^= 1;
        } else {
            fake::write_u32(c.x[22] + layout::INTERVAL, 0x40a12345);
        }
        let before = total(5, MISMATCH);
        run(tail, &mut c);
        assert_eq!(total(5, MISMATCH), before + 1, "{head} {x:?} {v:?}");
    }
    for (site, integers, first_vector) in [
        (Site::CreateIndex, &[28][..], 8),
        (Site::CreateEntries, &[26, 27, 28][..], 8),
        (Site::Velocity, &[24, 25, 26, 27][..], 15),
    ] {
        let candidate = Regs { x: [0; 32], v: [[0; 2]; 32], fpcr: 0, fpsr: 0, nzcv: 0 };
        for &i in integers {
            let mut lifted = candidate.clone();
            lifted.x[i] = 1;
            assert!(site.diff(&candidate, &lifted).is_some());
        }
        for i in first_vector..=15 {
            let mut lifted = candidate.clone();
            lifted.v[i][1] = 1;
            assert!(site.diff(&candidate, &lifted).is_none());
            lifted.v[i][0] = 1;
            assert!(site.diff(&candidate, &lifted).is_some());
        }
    }
    let mut c = at_site("vfx.pemit", BASE);
    let before = total(1, MISMATCH);
    run("vfx.pemit", &mut c);
    fake::write(BASE + 0x6000, &[0x55; 4]);
    run("vfx.pemitEnd", &mut c);
    assert_eq!(total(1, MISMATCH), before + 1);
}

/// Every head's site.
const HEADS: [(&str, Site); 13] = [
    ("vfx.gravity", Site::Gravity),
    ("vfx.velocity", Site::Velocity),
    ("vfx.pemit", Site::Pemit),
    ("vfx.clocks", Site::Clocks),
    ("vfx.liveList", Site::LiveList),
    ("vfx.rows1", Site::Rows1),
    ("vfx.rows2", Site::Rows2),
    ("vfx.createIndex", Site::CreateIndex),
    ("vfx.createEntries", Site::CreateEntries),
    ("vfx.count", Site::Count),
    ("vfx.packet", Site::Packet),
    ("vfx.reschedule", Site::Reschedule),
    ("vfx.advance", Site::Advance),
];

#[test]
fn patched_code_runs_translated() {
    let _guard = locked();
    // Every head the site table declares (so a build installs it) names the code its kernel stands in for.
    for piece in &PIECES {
        for &(name, _, _) in piece.heads {
            let site = HEADS.iter().find(|(n, _)| *n == name).unwrap_or_else(|| panic!("{name}")).1;
            assert!(SiteId::by_name(name).is_none() || site.code().is_some(), "{name} is wired without its code");
        }
    }
    let mut wired = 0;
    for (name, site) in HEADS {
        let Some(code) = site.code() else { continue };
        wired += 1;
        // A one-byte patch at the end of the last span, or a build that does not say: translated, nothing written, in
        // either mode (the fixture forgets the last answer).
        let &(a, n) = code.spans().last().unwrap();
        for mode in [Mode::On, Mode::Check] {
            for writes in [Some(vec![(a + n - 1, a + n)]), None] {
                declined(name, PATCHED, |_| {
                    MODE.store(mode as u8, Relaxed);
                    host_sys::info::set_exefs_writes(writes);
                });
            }
        }
        // No patch at all: answered (velocity where its kernel was built for v3).
        let mut c = at_site(name, BASE);
        MODE.store(Mode::On as u8, Relaxed);
        host_sys::info::set_exefs_writes(Some(vec![]));
        assert_eq!(run(name, &mut c), i32::from(site != Site::Velocity || fast()), "{name}");
        // The answer is kept: a list published later is not asked.
        host_sys::info::set_exefs_writes(None);
        assert!(code.is_stock(), "{name}");
    }
    assert_eq!(wired, 3); // (create index, create entries, velocity)
}

#[test]
fn v3_pieces_decline_on_a_baseline_build() {
    let _guard = locked();
    if fast() {
        return;
    }
    PLAIN.set(false);
    for (p, piece) in PIECES.iter().enumerate() {
        if matches!(piece.level, Level::Any) {
            continue;
        }
        fake::reset();
        fake::set_switch("HOS_NATIVE_VFX", "1");
        MODE.store(u8::MAX, Relaxed);
        let installed = callbacks();
        for &(name, _, _) in piece.heads {
            assert_eq!(installed.iter().any(|(s, _)| *s == name), SiteId::by_name(name).is_some(), "{name}");
            for mode in [Mode::On, Mode::Check] {
                let answered = total(p, ANSWER);
                declined(name, "isa", |_| MODE.store(mode as u8, Relaxed));
                assert_eq!(total(p, ANSWER), answered, "{name}");
            }
        }
    }
    PLAIN.set(true);
}

// Gravity is unwired: no build's table places its site, so its comparison stands aside on the build it was written
// for as on any other, before any guest read.
#[test]
fn gravity_check_stands_aside_unplaced() {
    let _guard = locked();
    let lift = REASONS.iter().position(|&s| s == "lift").unwrap();
    for build in ["e0f3ccfaf50065ae4ea01eb5aeb13b1a45da3348", "0000000000000000000000000000000000000000"] {
        let mut c = at_site("vfx.gravity", BASE);
        fake::set_build("test", build);
        assert!(!game_sites::placed("vfx.gravity"), "{build}");
        MODE.store(Mode::Check as u8, Relaxed);
        let before = total(0, lift);
        assert_eq!(run("vfx.gravity", &mut c), 0);
        assert_eq!(total(0, lift), before + 1);
    }
}

#[test]
fn check_pairs_recursion_shared_exits_and_abandoned_frames() {
    let _guard = locked();
    MODE.store(Mode::Check as u8, Relaxed);
    PENDING.with_borrow_mut(Vec::clear);
    let mut c = at_site("vfx.clocks", BASE);
    let outer = c.x[31];
    let before = total(2, COMPARE);
    run("vfx.clocks", &mut c);
    c.x[31] -= 0x200;
    run("vfx.clocks", &mut c);
    assert_eq!(PENDING.with_borrow(Vec::len), 2);
    c.x[31] -= 0x200;
    run("vfx.clocksEnd", &mut c);
    assert_eq!(total(2, COMPARE), before);
    c.x[31] = outer;
    run("vfx.updateReturn", &mut c);
    assert_eq!(PENDING.with_borrow(Vec::len), 1);
    run("vfx.clocksEnd", &mut c);
    assert_eq!(total(2, COMPARE), before + 1);
    run("vfx.clocks", &mut c);
    c.x[31] += 0x100;
    run("vfx.updateReturn", &mut c);
    c.x[31] = outer;
    run("vfx.clocksEnd", &mut c);
    assert_eq!(total(2, COMPARE), before + 1);

    let mut c = at_site("vfx.rows1", BASE);
    let before = total(3, COMPARE);
    run("vfx.rows1", &mut c);
    run("vfx.rows2", &mut c);
    assert_eq!(PENDING.with_borrow(Vec::len), 2);
    run("vfx.rowsEnd", &mut c);
    assert_eq!(total(3, COMPARE), before + 2);
    let mut c = at_site("vfx.reschedule", BASE);
    c.x[8] = c.x[22];
    let before = total(5, COMPARE);
    run("vfx.reschedule", &mut c);
    run("vfx.advance", &mut c);
    assert_eq!(PENDING.with_borrow(Vec::len), 2);
    run("vfx.timeEnd", &mut c);
    assert_eq!(total(5, COMPARE), before + 2);
}

#[test]
fn diagnostic_grants_and_host_float_control() {
    let _guard = locked();
    unsafe extern "C" fn stray(c: &ffi::Clocks, why: &mut i32) -> i32 {
        assert!((c.write)(c.emitter + 0x440, 4).is_null());
        *why = 2;
        0
    }
    ECALC.set(Some(stray));
    declined("vfx.clocks", "check store", |_| MODE.store(Mode::Check as u8, Relaxed));
    // A destination asked for before its extent is known can miss the copies; a decline for another reason keeps it.
    unsafe extern "C" fn wide_then_ring(c: &ffi::Clocks, why: &mut i32) -> i32 {
        assert!((c.write)(c.emitter + 0x440, 4).is_null());
        *why = 3;
        0
    }
    ECALC.set(Some(wide_then_ring));
    declined("vfx.clocks", "ring", |_| MODE.store(Mode::Check as u8, Relaxed));
    ECALC.set(None);
    // A read through the resolver after a candidate store sees the private bytes.
    let _c = fixture(BASE);
    memory::begin::<true>();
    memory::copies(vec![(BASE, 8)]).unwrap();
    unsafe {
        memory::store::<true>(BASE + 1, 1).cast::<u8>().write(77);
        assert_eq!(memory::read::<true>(BASE + 1, 1).cast::<u8>().read(), 77);
    }
    assert_eq!(fake::read(BASE + 1, 1), [0]);
    memory::take();

    // Coalesce marks within one page and keep both pages of a crossing write.
    memory::begin::<false>();
    for (offset, size) in [(8, 4), (16, 4), (0xffe, 4)] {
        assert!(!memory::store::<false>(BASE + offset, size).is_null());
    }
    assert!(fake::marks().is_empty());
    memory::mark();
    assert_eq!(fake::marks(), [(BASE + 8, 12), (BASE + 0xffe, 4)]);

    // No arithmetic here while a non-default host rounding mode is installed.
    let mut saved: u32 = 0;
    unsafe {
        std::arch::asm!("stmxcsr [{}]",in(reg) &mut saved,options(nostack));
    }
    let different = saved | (1 << 13);
    let mut c = fixture(BASE);
    MODE.store(Mode::On as u8, Relaxed);
    let reason = REASONS.iter().position(|s| *s == "mxcsr").unwrap();
    let before = total(2, reason);
    unsafe {
        std::arch::asm!("ldmxcsr [{}]",in(reg) &different,options(nostack));
    }
    let result = run("vfx.clocks", &mut c);
    unsafe {
        std::arch::asm!("ldmxcsr [{}]",in(reg) &saved,options(nostack));
    }
    assert_eq!(result, 0);
    assert_eq!(total(2, reason), before + 1);
}

#[test]
fn velocity_declines_and_patch_coverage() {
    let _guard = locked();
    let name = "vfx.velocity";
    declined(name, "fpcr", |c| c.fpcr = 1 << 22);
    if !fast() {
        declined(name, "isa", |_| {});
        return;
    }
    declined(name, "range", |c| c.x[2] = LIMIT - 16);
    declined(name, "generator", |_| fake::write_u64(BASE + 0x6000, BASE + 0x7100));
    declined(name, "store", |c| {
        let record = LIMIT - 36;
        fake::map(record, 36);
        fake::write_u64(c.x[1] + layout::VELOCITY_RECORD, record);
        fake::write_u32(BASE + layout::VELOCITY_TYPE, 5);
    });
    declined(name, "image", |_| fake::set_image_span(BASE + 0x4000, BASE + 0x4001));
    declined(name, "alias", |c| fake::write_u64(c.x[2] + layout::VELOCITY_GENERATOR, c.x[31]));
    // A patch of the basis data (not of the code) leaves only the world and cone paths to the translation.
    for coverage in layout::VELOCITY_BASIS.iter().map(|&(a, n)| Some(vec![(a + n - 1, a + n)])) {
        for world in [true, false] {
            declined(name, "constant", |_| {
                if world {
                    fake::write(BASE + 0x60, &[1]);
                } else {
                    fake::write_u32(BASE + 0x1100 + 0x58 * 4, 1.0f32.to_bits());
                }
                host_sys::info::set_exefs_writes(coverage.clone());
            });
        }
    }
    host_sys::info::set_exefs_writes(Some(vec![(BASE, BASE + 1)]));
    assert_eq!(host_sys::info::exefs_overlaps(&layout::VELOCITY_BASIS), Some(false));
    // Executed initial-speed product on the round-up boundary in the amended kit.
    for fz in [false, true] {
        let mut c = at_site(name, BASE);
        c.fpcr = if fz { 1 << 24 } else { 0 };
        MODE.store(Mode::On as u8, Relaxed);
        fake::write_u32(BASE + 0x1100 + 0x38 * 4, f32::MIN_POSITIVE.to_bits());
        fake::write_u32(BASE + 0x5000 + 0x3a0, 1.0f32.to_bits() - 1);
        let ix = REASONS.iter().position(|&s| s == "value").unwrap();
        let prior = total(6, ix);
        assert_eq!(run(name, &mut c), i32::from(!fz));
        assert_eq!(total(6, ix) - prior, i64::from(fz));
    }
}

fn mxcsr() -> u32 {
    let mut word: u32 = 0;
    // SAFETY: stores the calling thread's MXCSR in a local.
    unsafe { std::arch::asm!("stmxcsr [{}]", in(reg) &mut word, options(nostack)) };
    word
}
fn set_mxcsr(word: u32) {
    // SAFETY: loads a control word with every reserved bit clear.
    unsafe { std::arch::asm!("ldmxcsr [{}]", in(reg) &word, options(nostack)) };
}
// A game thread's MXCSR follows FPCR.FZ (host/hos_thread.c a64_fpn_mxcsr): FTZ and DAZ set with FZ. Gravity and
// velocity answer under it at both FZ values as under the default word, with the same bytes, and hand the control bits
// back as they found them. A word no game thread has declines with nothing written. No arithmetic here while a foreign
// word is installed.
#[test]
fn gravity_and_velocity_take_a_game_threads_float_control() {
    let _guard = locked();
    let saved = mxcsr();
    let mxcsr_reason = REASONS.iter().position(|s| *s == "mxcsr").unwrap();
    let flags = 0x21; // (inexact and invalid, sticky)
    for name in ["vfx.gravity", "vfx.velocity"] {
        let piece = PIECES.iter().position(|p| p.heads.iter().any(|(n, _, _)| *n == name)).unwrap();
        let call = |fz: bool, scene: usize, word: u32| {
            let mut c = at_site(name, BASE);
            c.fpcr = u64::from(fz) << 24;
            MODE.store(Mode::On as u8, Relaxed);
            match (name, scene) {
                (_, 0) => {}
                // (a subnormal base for a non-unit strength: gravity's own flushing of guest inputs)
                ("vfx.gravity", _) => {
                    fake::write_u32(BASE + 0x1700, 1);
                    fake::write_u64(BASE + 0x38, BASE + 0x1780);
                    fake::write_u32(BASE + 0x1780, 100.0f32.to_bits());
                }
                // (the initial speed's product on the FZ round-up boundary: velocity's result flushing left off)
                _ => {
                    fake::write_u32(BASE + 0x1100 + 0x38 * 4, f32::MIN_POSITIVE.to_bits());
                    fake::write_u32(BASE + 0x5000 + 0x3a0, 1.0f32.to_bits() - 1);
                }
            }
            let declines = total(piece, mxcsr_reason);
            let regs = (c.x, c.vreg, c.fpcr, c.fpsr);
            set_mxcsr(word);
            let answered = run(name, &mut c);
            let after = mxcsr();
            set_mxcsr(saved);
            // (the control bits as found; a sticky flag may be added, as the kits allow: nothing reads them)
            assert!(
                after & !0x3f == word & !0x3f && after & word == word,
                "{name} left MXCSR {after:#x} from {word:#x}"
            );
            let declined = total(piece, mxcsr_reason) - declines;
            (answered, declined, fake::read(BASE, 0x8000), regs == (c.x, c.vreg, c.fpcr, c.fpsr))
        };
        for fz in [false, true] {
            let game = if fz { 0x9fc0 } else { 0x1f80 };
            for scene in 0..2 {
                let plain = call(fz, scene, 0x1f80 | flags);
                assert_eq!(plain.1, 0, "{name}");
                assert_eq!(plain.0, i32::from(name == "vfx.gravity" || (fast() && !(fz && scene == 1))), "{name}");
                assert!(call(fz, scene, game | flags) == plain, "{name} fz {fz} scene {scene}");
            }
            at_site(name, BASE);
            let untouched = fake::read(BASE, 0x8000);
            // Round toward zero, an unmasked invalid operation, FTZ or DAZ alone, or both against FZ clear.
            let mut foreign = vec![game | 0x6000, game & !0x80, 0x9f80, 0x1fc0];
            if !fz {
                foreign.push(0x9fc0);
            }
            for word in foreign {
                assert!(call(fz, 0, word | flags) == (0, 1, untouched.clone(), true), "{name} at {word:#x}");
            }
        }
    }
    assert_eq!(mxcsr(), saved);
}
