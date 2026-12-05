use super::*;
use game_sites::{Handler, SiteId};
use host_sys::{Ctx, fake};
use layout::{INTERVAL, MASK, MATRIX, NUMERIC, PRIMARY};

type ClocksKernel = unsafe extern "C" fn(&ffi::Clocks, &mut i32) -> i32;
thread_local! {pub(super) static ECALC:Cell<Option<ClocksKernel>>=const{Cell::new(None)};}
unsafe extern "C" fn missing_stores(_: &ffi::Clocks, why: &mut i32) -> i32 {
    *why = 0;
    1
}
fn run(name: &str, c: &mut Ctx) -> i32 {
    let f = callbacks().into_iter().find(|(s, _)| *s == name).unwrap().1;
    Handler::Fn(f).run_for_test(SiteId::by_name(name).unwrap(), c)
}
fn fixture(base: u64) -> Ctx {
    fake::reset();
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
    fake::reset();
    fake::set_switch("HOS_NATIVE_VFX", "0");
    MODE.store(u8::MAX, Relaxed);
    assert!(callbacks().is_empty());
    fake::set_switch("HOS_NATIVE_VFX", "1");
    MODE.store(u8::MAX, Relaxed);
    assert_eq!(callbacks().len(), PIECES.iter().filter(|p| p.enabled).map(|p| p.heads.len()).sum::<usize>());
    STATS.reset();
    for base in [1 << 36, (1 << 39) - 0x8000] {
        for (piece_index, piece) in PIECES.iter().enumerate().filter(|(_, p)| p.enabled) {
            for &(name, _) in piece.heads {
                let mut c = at_site(name, base);
                MODE.store(Mode::On as u8, Relaxed);
                let fast = unsafe { ffi::vfx_fast_build() } != 0;
                let gated = matches!(name, "vfx.rows1" | "vfx.rows2" | "vfx.gravity" | "vfx.pemit");
                assert_eq!(run(name, &mut c), i32::from(fast || !gated), "{name}");
                assert_eq!(c.fpsr, 1 << 27);
                let expected = fake::read(base, 0x8000);
                let expected_x = c.x;
                let expected_v = c.vreg;
                let answered = fast || !gated;
                // A range the real host refuses too, including when the stand-in has no mapping.
                c.x.fill(1 << 40);
                assert_eq!(run(name, &mut c), 0, "{name} invalid address");
                c = at_site(name, base);
                MODE.store(Mode::Check as u8, Relaxed);
                let before = fake::read(base, 0x8000);
                let compared = STATS.get(piece_index, COMPARE);
                if name == "vfx.gravity" {
                    fake::add_function(layout::GRAVITY, move |_| {
                        fake::write(base, &expected);
                        host_sys::call::CallResult::default()
                    });
                    assert_eq!(run(name, &mut c), i32::from(answered));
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
                assert_eq!(STATS.get(piece_index, COMPARE), compared + i64::from(answered), "{name}");
                assert_eq!(STATS.get(piece_index, MISMATCH), 0, "{name}");
            }
        }
    }
    STATS.reset();
    MODE.store(Mode::On as u8, Relaxed);
    let base = 1 << 36;
    let mut c = fixture(base);
    fake::set_ab("HOS_NATIVE_VFX", Some(0));
    assert_eq!(run("vfx.clocks", &mut c), 0);
    fake::set_ab("HOS_NATIVE_VFX", Some(1));
    assert_eq!(run("vfx.clocks", &mut c), 1);
    fake::set_image_span(base + PRIMARY, base + PRIMARY + 4);
    assert_eq!(run("vfx.clocks", &mut c), 0);
    assert_eq!(STATS.get(2, REASONS.iter().position(|&s| s == "image").unwrap()), 1);
    fake::set_image_span(0, 0);
    fake::set_switch("HOS_NATIVE_VFX", "check");
    MODE.store(u8::MAX, Relaxed);
    assert_eq!(
        callbacks().len(),
        PIECES.iter().filter(|p| p.enabled).map(|p| p.heads.len() + p.ends.len()).sum::<usize>()
    );
    fake::write_u64(base + MASK, u64::MAX);
    ECALC.set(Some(missing_stores));
    assert_eq!(run("vfx.clocks", &mut c), 0);
    assert_eq!(fake::read(base + MASK, 8), [255; 8]);
    fake::write_u64(base + MASK, 0); // The translated pass clears this field.
    run("vfx.clocksEnd", &mut c);
    ECALC.set(None);
    assert_eq!(STATS.get(2, MISMATCH), 1);
    assert_eq!(STATS.get(2, COMPARE), 1);
    run("vfx.clocks", &mut c);
    run("vfx.clocks", &mut c);
    run("vfx.clocksEnd", &mut c);
    assert_eq!(STATS.get(2, OPEN), 1);
    assert_eq!(STATS.get(2, MISMATCH), 1);
    end();
    assert!(fake::log_lines().iter().any(|(_, l)| l.contains("vfx declines ecalc") && l.contains("image")));
}
