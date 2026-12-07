//! The hooks on the stand-in host, game-free: which callbacks the switch installs, what each hook writes and hands back
//! against its kernel run on the same bytes, the declines and their reasons, check mode's compare (and planted faults
//! it must catch), `HOS_AB`, the float status, and the counts' lines. The data are made up (none is the game's: the
//! constants, the table and the effect's parameters are round numbers); guest memory sits at 64 GB and just below the
//! window's top (2^39), as the game's heap and stacks do. The kernels' exactness against the game's routines is held
//! offline, in an Arm emulator: it needs the game.

use core::sync::atomic::AtomicU32;
use core::sync::atomic::Ordering::Relaxed;

use game_sites::{Handler, SiteId};
use host_sys::Ctx;
use host_sys::call::CallResult;
use host_sys::fake;
use native_hook::Stock;

use crate::ffi::{self, AngleCall, ReverbConstants};
use crate::layout::{
    ANGLE_FN, ATAN_TABLE_CELL, BUILD, EMITTER_CODE, EMITTER_FN, FOLD_AT, MIX_AT, MONO_AT, NEAR_LIMIT_AT, REVERB_CODE,
    REVERB_FN, TABLE_AT,
};
use crate::stats::{self, Piece, Reason, S};
use crate::{Mode, reverb, test_start, triggers};

/// The heap's start (64 GB): the data.
const HEAP: u64 = 1 << 36;
/// Just below the window's top (2^39): the stack.
const TOP: u64 = (1 << 39) - 0x1_0000;
const SP: u64 = TOP + 0x8000;

/// The site's callback run on `c`, as the hook would.
fn run(site: &str, c: &mut Ctx) -> i32 {
    if site == "fx.reverb" {
        // Reverb uses the guest context and never inspects the site ID.
        return Handler::Fn(reverb::on_reverb).run_for_test(SiteId::by_name("fx.emitterAxes").unwrap(), c);
    }
    if site == "fx.angle" {
        // The angle fraction is unwired (no site row): its hook, as a site would run it; it never inspects the site ID.
        return Handler::Fn(triggers::on_angle).run_for_test(SiteId::by_name("fx.emitterAxes").unwrap(), c);
    }
    let f = crate::callbacks().into_iter().find(|(s, _)| *s == site).unwrap_or_else(|| panic!("{site}: no callback")).1;
    Handler::Fn(f).run_for_test(SiteId::by_name(site).expect("a site of the table"), c)
}

/// The stand-in host emptied, the supported build set again (the hooks are installed for it alone).
fn fresh() {
    fake::reset();
    fake::set_build("test", BUILD);
}

/// Whether this build's reverb kernel does the work (AVX2 and FMA); below that every reverb call runs lifted.
fn fast() -> bool {
    ffi::reverb_fast()
}

fn f32s(v: &[f32]) -> Vec<u8> {
    v.iter().flat_map(|f| f.to_le_bytes()).collect()
}

fn i32s(v: &[i32]) -> Vec<u8> {
    v.iter().flat_map(|f| f.to_le_bytes()).collect()
}

/// What of a context a test compares (`Ctx` is no `Clone`).
#[derive(Debug, PartialEq)]
struct Snap {
    x: [u64; 32],
    vreg: [[u64; 2]; 32],
    fpcr: u64,
    fpsr: u64,
}

fn snap(c: &Ctx) -> Snap {
    Snap { x: c.x, vreg: c.vreg, fpcr: c.fpcr, fpsr: c.fpsr }
}

/// A context with recognisable callee-saved and scratch registers.
fn ctx() -> Ctx {
    let mut c = Ctx::zeroed();
    for r in 8..30 {
        c.x[r] = 0x1900 + r as u64;
    }
    for r in 0..32 {
        c.vreg[r] = [0x8800 + r as u64, 0x8900 + r as u64];
    }
    c.x[31] = SP;
    c
}

/// The image's pages these routines read (their constants, the table's cell) and the data's.
fn memory() {
    memory_with_reverb_table(0x2000);
}

fn memory_with_reverb_table(mapped_bytes: usize) {
    if host_sys::mem::range(HEAP, 1).is_none() {
        fake::map(HEAP, 0x4_0000);
        fake::map(TOP, 0x1_0000);
        fake::map(0x83e4_0000, 0x2000);
        fake::map(0x83e6_0000, 0x1000);
        fake::map(TABLE_AT & !0xfff, mapped_bytes);
        fake::map(ATAN_TABLE_CELL & !0xfff, 0x1000);
    }
}

// ---- the emitter axes ----

const LINK: u64 = HEAP + 0x1_0000;
const MATRIX: u64 = HEAP + 0x1_1000;

fn emitter() -> Ctx {
    memory();
    fake::write(MATRIX, &f32s(&[2.0, 0.0, 0.0, 0.0, 0.0, 3.0, 4.0, 0.0, 0.5, 0.5, 0.5, 0.5, 10.0, 20.0, 30.0, 1.0]));
    let mut c = ctx();
    (c.x[0], c.x[1]) = (LINK, MATRIX);
    c
}

fn emitter_want() -> ([u8; 64], [u8; 80]) {
    let m: [u8; 64] = fake::read(MATRIX, 64).try_into().unwrap();
    (m, triggers::emitter_kernel(&m, 0).expect("the kernel answers"))
}

#[test]
fn the_switch_decides_the_callbacks() {
    let _g = test_start(Mode::Off);
    assert!(crate::callbacks().is_empty());
    for m in [Mode::On, Mode::Check] {
        crate::MODE.store(m as u8, core::sync::atomic::Ordering::Relaxed);
        let sites: Vec<_> = crate::callbacks().into_iter().map(|(s, _)| s).collect();
        assert_eq!(sites, ["fx.emitterAxes"]);
        assert!(SiteId::by_name("fx.reverb").is_none());
        assert!(SiteId::by_name("fx.angle").is_none());
        for s in sites {
            assert!(SiteId::by_name(s).is_some(), "{s} is a row of the table");
        }
    }
}

#[test]
fn the_mode_is_read_by_the_switches_rule() {
    let _g = test_start(Mode::On);
    for (v, m) in [("0", Mode::Off), ("off", Mode::Off), ("1", Mode::On), ("check", Mode::Check)] {
        fake::set_switch("HOS_NATIVE_FX", v);
        assert_eq!(crate::read_mode(), m, "{v}");
    }
}

#[test]
fn an_emitter_call_stores_the_copy_and_the_kernels_axes_and_returns() {
    let _g = test_start(Mode::On);
    let mut c = emitter();
    let before = snap(&c);
    let (m, out) = emitter_want();
    assert_eq!(run("fx.emitterAxes", &mut c), 1);
    assert_eq!(fake::read(LINK + 0x70, 64), m);
    assert_eq!(fake::read(LINK + 0x270, 80), out);
    assert_eq!(snap(&c), before, "every register as it was");
    assert_eq!(fake::marks(), [(LINK + 0x70, 64), (LINK + 0x270, 80)]);
    assert_eq!((stats::total(Piece::Emitter, S::Calls), stats::total(Piece::Emitter, S::Native)), (1, 1));
}

#[test]
fn an_emitter_call_over_the_early_word_or_declined_writes_nothing() {
    let _g = test_start(Mode::On);
    // (the matrix over the copy's word the routine stores early: read changed, declined)
    let mut c = emitter();
    let m = fake::read(MATRIX, 64);
    fake::write(LINK + 0x60, &m);
    c.x[1] = LINK + 0x60;
    let link = fake::read(LINK, 0x300);
    assert_eq!(run("fx.emitterAxes", &mut c), 0);
    assert_eq!(fake::read(LINK, 0x300), link);
    assert_eq!(stats::total_why(Piece::Emitter, Reason::Overlap), 1);
    // (the matrix at the copy's own place is read as it is: answered)
    c.x[1] = LINK + 0x70;
    fake::write(LINK + 0x70, &m);
    assert_eq!(run("fx.emitterAxes", &mut c), 1);
    // (the kernel's decline)
    triggers::KERNELS.set(triggers::Kernels { emitter: |_, _| None, ..triggers::Kernels::REAL });
    let mut c = emitter();
    let link = fake::read(LINK, 0x300);
    assert_eq!(run("fx.emitterAxes", &mut c), 0);
    assert_eq!(fake::read(LINK, 0x300), link);
    assert_eq!(stats::total_why(Piece::Emitter, Reason::Declined), 1);
    // (a matrix outside the window)
    c.x[1] = 1 << 39;
    assert_eq!(run("fx.emitterAxes", &mut c), 0);
    assert_eq!(stats::total_why(Piece::Emitter, Reason::Memory), 1);
}

#[test]
fn an_output_in_the_games_image_is_declined_before_any_store() {
    let _g = test_start(Mode::On);
    let mut c = emitter();
    let link = fake::read(LINK, 0x300);
    fake::set_image_span(LINK + 0x280, LINK + 0x284);
    assert_eq!(run("fx.emitterAxes", &mut c), 0);
    assert_eq!(fake::read(LINK, 0x300), link);
    assert_eq!(stats::total_why(Piece::Emitter, Reason::Image), 1);
    fake::set_image_span(0, 0);
    fake::set_main_image(host_sys::info::MainImage { base: LINK + 0x70, size: 4, code_end: LINK + 0x70 });
    assert_eq!(run("fx.emitterAxes", &mut c), 0);
    assert_eq!(fake::read(LINK, 0x300), link);
    assert_eq!(stats::total_why(Piece::Emitter, Reason::Image), 2);
    assert!(fake::marks().is_empty());
}

// ---- the angle fraction ----

const POINT: u64 = HEAP + 0x2_0000;
const FRAME: u64 = HEAP + 0x2_0100;
const ATAN: u64 = HEAP + 0x2_1000;

/// A listener at (1, 2, 3) turned a quarter round y, a point in front, a made-up arctangent table (each row's angle
/// and slope round numbers: not the engine's).
fn angle(axis: u32, side: u32, spread: f32) -> Ctx {
    memory();
    fake::write(POINT, &f32s(&[4.0, 2.5, 7.0]));
    fake::write(FRAME, &f32s(&[0.0, 0.0, 1.0, 1.0, 0.0, 1.0, 0.0, 2.0, -1.0, 0.0, 0.0, 3.0]));
    let rows: Vec<u8> = (0..129u32)
        .flat_map(|r| [(r * 0x0028_0000).to_le_bytes(), (40_000.0f32 + r as f32).to_le_bytes()].concat())
        .collect();
    fake::write(ATAN, &rows);
    fake::write_u64(ATAN_TABLE_CELL, ATAN);
    fake::write(NEAR_LIMIT_AT, &f32s(&[0.001]));
    let mut c = ctx();
    (c.x[0], c.x[1], c.x[2], c.x[3], c.x[4], c.x[5]) =
        (POINT, FRAME, 0x0800_0000, 0x3000_0000, u64::from(axis), u64::from(side));
    c.vreg[0] = [u64::from(spread.to_bits()) | 0xdead_0000_0000, 0x77];
    c
}

fn angle_want(c: &Ctx) -> Option<u32> {
    let p = |a| host_sys::mem::range(a, 1).unwrap().as_ptr().cast_const();
    let call = AngleCall {
        position: p(POINT),
        matrix: p(FRAME),
        table: p(ATAN),
        near_limit: 0.001f32.to_bits(),
        spread: c.vreg[0][0] as u32,
        lo: c.x[2] as u32,
        hi: c.x[3] as u32,
        axis: c.x[4] as u32,
        side_axis: c.x[5] as u32,
        fz: 0,
    };
    triggers::angle_kernel(&call)
}

#[test]
fn an_angle_call_sets_the_fraction_and_leaves_every_other_register() {
    let _g = test_start(Mode::On);
    for (axis, side, spread) in [(2, 2, 1.0), (0, 1, 0.5), (1, 2, 0.25)] {
        let mut c = angle(axis, side, spread);
        let want = angle_want(&c).expect("the kernel answers");
        let mut before = snap(&c);
        before.vreg[0] = [u64::from(want), 0];
        assert_eq!(run("fx.angle", &mut c), 1);
        assert_eq!(snap(&c), before, "v0 the fraction (the rest zero), every other register as it was");
    }
    assert!(fake::marks().is_empty(), "nothing a caller can see is written");
    assert_eq!(stats::total(Piece::Angle, S::Native), 3);
}

#[test]
fn an_angle_call_declined_writes_nothing() {
    let _g = test_start(Mode::On);
    // (an axis number above 2: declined before the kernel)
    let mut c = angle(3, 0, 0.5);
    let before = snap(&c);
    assert_eq!(run("fx.angle", &mut c), 0);
    assert_eq!(snap(&c), before);
    assert_eq!(stats::total_why(Piece::Angle, Reason::Axis), 1);
    // (a singular frame: the kernel declines)
    let mut c = angle(0, 1, 0.5);
    fake::write(FRAME, &f32s(&[0.0; 12]));
    let before = snap(&c);
    assert_eq!(run("fx.angle", &mut c), 0);
    assert_eq!(snap(&c), before);
    assert_eq!(stats::total_why(Piece::Angle, Reason::Declined), 1);
    // (the point in the routine's frame below the stack pointer)
    let mut c = angle(2, 2, 1.0);
    fake::write(SP - 0x20, &f32s(&[4.0, 2.5, 7.0]));
    c.x[0] = SP - 0x20;
    let before = snap(&c);
    assert_eq!(run("fx.angle", &mut c), 0);
    assert_eq!(snap(&c), before);
    assert_eq!(stats::total_why(Piece::Angle, Reason::Overlap), 1);
    // (the table's cell pointing outside the window)
    let mut c = angle(2, 2, 1.0);
    fake::write_u64(ATAN_TABLE_CELL, 1 << 40);
    assert_eq!(run("fx.angle", &mut c), 0);
    assert_eq!(stats::total_why(Piece::Angle, Reason::Memory), 1);
}

#[test]
fn the_angle_takes_the_near_limit_only_on_the_spreads_path() {
    static GIVEN: AtomicU32 = AtomicU32::new(1);
    let _g = test_start(Mode::On);
    triggers::KERNELS.set(triggers::Kernels {
        angle: |call| {
            GIVEN.store(call.near_limit, Relaxed);
            triggers::angle_kernel(call)
        },
        ..triggers::Kernels::REAL
    });
    // (a NaN near limit: the calls off the spread's path (a spread of 1 or more, or the two axis numbers equal) never
    // see it, the kernel is given +0, and they are answered as with any other)
    for (axis, side, spread) in [(2, 2, 1.0), (0, 1, 1.0), (0, 1, 2.0), (1, 1, 0.5)] {
        let mut c = angle(axis, side, spread);
        fake::write(NEAR_LIMIT_AT, &f32s(&[f32::NAN]));
        let want = angle_want(&c).expect("the kernel answers");
        assert_eq!(run("fx.angle", &mut c), 1, "axis {axis} side {side} spread {spread}");
        assert_eq!(c.vreg[0], [u64::from(want), 0]);
        assert_eq!(GIVEN.load(Relaxed), 0);
    }
    // (on the spread's path, a spread below 1 (-0 too) and the axis numbers different, it is the routine's input)
    for spread in [0.5, -0.0, 0.0] {
        let mut c = angle(0, 1, spread);
        fake::write(NEAR_LIMIT_AT, &f32s(&[f32::NAN]));
        run("fx.angle", &mut c);
        assert_eq!(GIVEN.load(Relaxed), f32::NAN.to_bits(), "spread {spread}");
    }
    triggers::KERNELS.set(triggers::Kernels::REAL);
}

#[test]
fn the_angles_image_words_are_read_in_the_image_span_as_outside_it() {
    let _g = test_start(Mode::On);
    let mut want = Vec::new();
    for (axis, side, spread) in [(2, 2, 1.0), (0, 1, 0.5), (1, 2, 0.25)] {
        let mut c = angle(axis, side, spread);
        assert_eq!(run("fx.angle", &mut c), 1);
        want.push(c.vreg[0]);
    }
    // (the span over both words: they are copied from the window, not through copy_out)
    fake::set_image_span(NEAR_LIMIT_AT & !0xfff, (ATAN_TABLE_CELL | 0xfff) + 1);
    for ((axis, side, spread), w) in [(2, 2, 1.0), (0, 1, 0.5), (1, 2, 0.25)].into_iter().zip(want) {
        let mut c = angle(axis, side, spread);
        assert_eq!(run("fx.angle", &mut c), 1);
        assert_eq!(c.vreg[0], w);
    }
    assert!(crate::image_read(ATAN_TABLE_CELL, &mut [0; 8]));
    // (a range past the span's end, or into a page nothing maps: copy_out decides, and declines it)
    assert!(!crate::image_read(ATAN_TABLE_CELL | 0xffc, &mut [0; 8]));
}

// ---- the reverb ----

const EFFECT: u64 = HEAP + 0x3_0000;
const BLOCK: u64 = HEAP + 0x3_1000;
const BUFFERS: u64 = HEAP + 0x3_2000;
const LINES: u64 = HEAP + 0x3_8000;
const COUNT: u32 = 48;

/// The routine's constants at their places in the image (made up: round mixing and fold vectors, a linear
/// interpolation table, a mono scale of a half).
fn constants() {
    for (i, &a) in MIX_AT.iter().enumerate() {
        let r: Vec<f32> = (0..4).map(|k| if k == i { 0.5 } else { 0.125 }).collect();
        fake::write(a, &f32s(&r));
    }
    fake::write(FOLD_AT[0], &f32s(&[1.0, 0.0, 0.5, 0.0]));
    fake::write(FOLD_AT[1], &f32s(&[0.0, 1.0, 0.0, 0.5]));
    let table: Vec<f32> = (0..128)
        .flat_map(|f| {
            let t = f as f32 / 128.0;
            [1.0 - t, t, 0.0, 0.0]
        })
        .collect();
    fake::write(TABLE_AT, &f32s(&table));
    fake::write(MONO_AT, &f32s(&[0.5]));
}

/// An effect of `channels` channels with both stages on, its lines in one block of memory, `COUNT` samples a buffer.
fn reverb(channels: u32) -> Ctx {
    memory();
    constants();
    reverb_effect(channels)
}

fn reverb_effect(channels: u32) -> Ctx {
    let e = EFFECT;
    fake::write(e, &[0u8; 0x610]);
    fake::write(e + 0x2a0, &[1, 0]);
    fake::write_u32(e + 0x2a4, 2);
    fake::write(e + 0x2f8, &f32s(&[0.75]));
    fake::write(e + 0x300, &[1]);
    fake::write(e + 0x450, &[1]);
    // stage 1: four lines of 64 floats, a cell line of 32 cells
    let mut next = LINES;
    let mut take = |n: u64| {
        let a = next;
        next += n;
        a
    };
    for j in 0..4u64 {
        let a = take(64 * 4);
        fake::write(a, &f32s(&(0..64).map(|i| (i as f32 - 20.0) * 0.25 + j as f32).collect::<Vec<_>>()));
        fake::write_u64(e + 0x350 + 8 * j, a);
    }
    fake::write(e + 0x370, &i32s(&[64, 64 * 1024]));
    fake::write(e + 0x378, &i32s(&[10 * 1024 + 100, 20 * 1024, 30 * 1024 + 512, 40 * 1024]));
    fake::write(e + 0x388, &i32s(&[5, 10 * 1024 + 100, 20 * 1024, 30 * 1024 + 512, 40 * 1024]));
    let cells = take(32 * 16);
    fake::write(cells, &f32s(&(0..128).map(|i| (i % 7) as f32 - 3.0).collect::<Vec<_>>()));
    fake::write_u64(e + 0x3a0, cells);
    fake::write(e + 0x3b0, &f32s(&[0.25, 0.25, 0.25, 0.25, 0.5, 0.5, 0.5, 0.5]));
    fake::write(e + 0x3d0, &i32s(&[32, 3, 17]));
    fake::write(e + 0x3e0, &f32s(&[0.5; 12]));
    fake::write(e + 0x410, &f32s(&[0.125; 16]));
    // stage 2: a cell line of 32 cells, two sets of four lines
    let cells2 = take(32 * 16);
    fake::write(cells2, &f32s(&(0..128).map(|i| (i % 5) as f32 * 0.5).collect::<Vec<_>>()));
    fake::write_u64(e + 0x490, cells2);
    fake::write(e + 0x49c, &i32s(&[32, 9]));
    for j in 0..4u64 {
        let (la, lb) = (take(40 * 4), take(56 * 4));
        fake::write(la, &f32s(&[0.5; 40]));
        fake::write(lb, &f32s(&[-0.25; 56]));
        fake::write_u64(e + 0x4a8 + 8 * j, la);
        fake::write_u64(e + 0x520 + 8 * j, lb);
    }
    fake::write(e + 0x4c8, &i32s(&[40, 40, 40, 40, 1, 7, 13, 39]));
    fake::write(e + 0x4f0, &f32s(&[0.5; 12]));
    fake::write(e + 0x540, &i32s(&[0, 11, 30, 55, 56, 56, 56, 56]));
    fake::write(e + 0x560, &f32s(&[0.25, 0.25, 0.25, 0.25, 0.5]));
    fake::write(e + 0x580, &f32s(&[0.25; 32]));
    fake::write(e + 0x600, &f32s(&[0.5, 0.25, 0.75]));
    // the buffers
    for i in 0..6u64 {
        let a = BUFFERS + i * 0x400;
        fake::write(a, &i32s(&(0..COUNT as i32).map(|n| (n - 24) * 1000 + i as i32 * 77).collect::<Vec<_>>()));
        fake::write_u64(BLOCK + 8 * i, a);
    }
    let mut c = ctx();
    (c.x[0], c.x[1], c.x[2], c.x[3]) = (EFFECT, u64::from(channels), BLOCK, u64::from(COUNT));
    c
}

/// Everything the reverb may write: the object, the buffers, the lines.
fn reverb_bytes() -> Vec<u8> {
    [fake::read(EFFECT, 0x610), fake::read(BUFFERS, 0x1800), fake::read(LINES, 0x2000)].concat()
}

/// The kernel run directly on the bytes of `reverb(channels)` (the hook's binding not used): what the routine leaves.
fn reverb_want(channels: u32) -> Vec<u8> {
    let c = reverb(channels);
    let h = |a: u64| host_sys::mem::range(a, 1).unwrap().as_ptr();
    let mut k = ReverbConstants { mix: [[0.0; 4]; 4], fold: [[0.0; 4]; 2], table: [[0.0; 4]; 128], mono: 0.0 };
    // SAFETY: the stand-in's mapped bytes, each field's size.
    unsafe {
        for (row, &a) in k.mix.iter_mut().zip(&MIX_AT) {
            core::ptr::copy_nonoverlapping(h(a), row.as_mut_ptr().cast(), 16);
        }
        for (row, &a) in k.fold.iter_mut().zip(&FOLD_AT) {
            core::ptr::copy_nonoverlapping(h(a), row.as_mut_ptr().cast(), 16);
        }
        core::ptr::copy_nonoverlapping(h(TABLE_AT), k.table.as_mut_ptr().cast(), 2048);
        core::ptr::copy_nonoverlapping(h(MONO_AT), (&raw mut k.mono).cast(), 4);
    }
    let used: &[usize] = match channels {
        2 => &[0, 1],
        4 => &[0, 1, 4, 5],
        _ => &[0, 1, 2, 3, 4, 5],
    };
    let mut io = [core::ptr::null_mut::<i32>(); 6];
    for &i in used {
        io[i] = h(BUFFERS + i as u64 * 0x400).cast();
    }
    let bias = (h(LINES) as usize).wrapping_sub(LINES as usize);
    let mut raised = 7;
    // SAFETY: the stand-in's bytes, every range the kernel touches mapped (one block for the lines: one bias).
    let r = unsafe {
        ffi::fx_reverb_process_v3(
            &k,
            h(EFFECT).cast(),
            bias,
            io.as_ptr(),
            channels,
            COUNT,
            (c.fpcr >> 24 & 1) as u32,
            0x9f,
            &mut raised,
        )
    };
    assert_eq!((r, raised), (0, 0), "the kernel answers the made-up effect");
    reverb_bytes()
}

#[test]
fn an_unreadable_second_table_page_declines_before_the_reverb_writes() {
    let _g = test_start(Mode::On);
    ffi::FAST.set(Some(true));
    reverb::KERNEL.set(|_, _| panic!("kernel ran with an incomplete table"));
    memory_with_reverb_table(0x1000);
    let mut c = reverb_effect(6);
    let entry = snap(&c);
    let before = reverb_bytes();
    assert_eq!(run("fx.reverb", &mut c), 0);
    assert_eq!(stats::total_why(Piece::Reverb, Reason::Memory), 1);
    assert_eq!(snap(&c), entry);
    assert_eq!(reverb_bytes(), before);
    assert!(fake::marks().is_empty());
}

#[test]
fn a_reverb_call_runs_the_kernel_on_the_routines_arguments_and_returns() {
    let _g = test_start(Mode::On);
    if !fast() {
        return below_v3_every_reverb_call_runs_lifted();
    }
    for channels in [2, 4, 6] {
        fresh();
        let want = reverb_want(channels);
        fresh();
        let mut c = reverb(channels);
        let entry = reverb_bytes();
        let before = snap(&c);
        assert_eq!(run("fx.reverb", &mut c), 1, "{channels} channels");
        let got = reverb_bytes();
        assert_ne!(got, entry, "the call wrote");
        assert_eq!(got, want, "{channels} channels: the kernel's bytes");
        assert_eq!(snap(&c), before, "every register as it was");
        let marks = fake::marks();
        assert!(marks.contains(&(BUFFERS, 4 * u64::from(COUNT))), "the buffers marked");
        assert!(marks.contains(&(EFFECT + 0x388, 20)), "the state marked");
    }
    assert_eq!(stats::total(Piece::Reverb, S::Native), 3);
}

/// A build below AVX2 and FMA (the reverb kernel's stand-in declines): every call runs lifted, a no-op too, nothing
/// written, the reason counted. Each reverb test runs this in such a build.
fn below_v3_every_reverb_call_runs_lifted() {
    for on in [1u8, 0] {
        let mut c = reverb(6);
        fake::write(EFFECT + 0x2a0, &[on]);
        let entry = reverb_bytes();
        assert_eq!(run("fx.reverb", &mut c), 0);
        assert_eq!(reverb_bytes(), entry);
    }
    assert_eq!(stats::total_why(Piece::Reverb, Reason::Kernel(ffi::REVERB_UNSUPPORTED)), 2);
    assert_eq!(stats::total(Piece::Reverb, S::Native), 0);
    // (the trigger kernels answer at every level)
    assert_eq!(run("fx.emitterAxes", &mut emitter()), 1);
    assert_eq!(run("fx.angle", &mut angle(0, 1, 0.5)), 1);
}

#[test]
fn on_a_cpu_without_avx2_and_fma_every_reverb_call_runs_lifted() {
    let _g = test_start(Mode::On);
    ffi::FAST.set(Some(false));
    below_v3_every_reverb_call_runs_lifted();
}

#[test]
fn an_unaligned_effect_object_is_answered_through_its_copy() {
    let _g = test_start(Mode::On);
    if !fast() {
        return below_v3_every_reverb_call_runs_lifted();
    }
    let want = reverb_want(6);
    fresh();
    let mut c = reverb(6);
    let obj = fake::read(EFFECT, 0x610);
    fake::write(EFFECT + 4, &obj);
    c.x[0] = EFFECT + 4;
    assert_eq!(run("fx.reverb", &mut c), 1);
    assert_eq!(fake::read(EFFECT + 4, 0x610), want[..0x610], "the state put back where the object is");
    assert_eq!(fake::read(BUFFERS, 0x1800), want[0x610..0x610 + 0x1800]);
    assert_eq!(fake::read(LINES, 0x2000), want[0x610 + 0x1800..]);
}

/// A block of memory with nothing mapped after it, for reads that must stop where the routine's do.
const SPARSE: u64 = HEAP + 0x10_0000;

#[test]
fn a_reverb_call_that_does_nothing_is_answered_and_writes_nothing() {
    let _g = test_start(Mode::On);
    if !fast() {
        return below_v3_every_reverb_call_runs_lifted();
    }
    for (on, channels, count) in [(0u8, 6u32, COUNT), (1, 3, COUNT), (1, 6, 0), (1, 6, u32::MAX)] {
        let mut c = reverb(channels);
        fake::write(EFFECT + 0x2a0, &[on]);
        c.x[3] = u64::from(count);
        let entry = reverb_bytes();
        assert_eq!(run("fx.reverb", &mut c), 1);
        assert_eq!(reverb_bytes(), entry);
    }
    assert_eq!(stats::total(Piece::Reverb, S::Noop), 4);
    // (an effect that is off is read no further than its flag: its flag the last byte mapped, nothing after it)
    fake::map(SPARSE, 0x1000);
    let mut c = reverb(6);
    c.x[0] = SPARSE + 0x1000 - 0x2a1;
    assert_eq!(run("fx.reverb", &mut c), 1);
    assert_eq!(stats::total(Piece::Reverb, S::Noop), 5);
    // (the effect on: the routine reads its buffer block before the channel count; a block with nothing behind it:
    // lifted)
    let mut c = reverb(3);
    c.x[2] = SPARSE + 0x1000 - 0x10;
    assert_eq!(run("fx.reverb", &mut c), 0);
    assert_eq!(stats::total_why(Piece::Reverb, Reason::Memory), 1);
}

/// A case of a call the hook declines: what it is, how it is made, the reason counted.
type Case = (&'static str, fn(&mut Ctx), Reason);

#[test]
fn a_reverb_call_the_hook_cannot_prove_runs_lifted_and_writes_nothing() {
    let _g = test_start(Mode::On);
    if !fast() {
        return below_v3_every_reverb_call_runs_lifted();
    }
    let cases: [Case; 12] = [
        ("more than 4096 samples", |c| c.x[3] = 4097, Reason::Count),
        ("a place outside its line", |_| fake::write(EFFECT + 0x388, &i32s(&[64])), Reason::Line),
        ("an empty line", |_| fake::write_u32(EFFECT + crate::layout::S1_LEN, 0), Reason::Line),
        ("an oversized line", |_| fake::write_u32(EFFECT + crate::layout::S2_A_LEN, (1 << 24) + 1), Reason::Line),
        (
            "a negative cell read position",
            |_| fake::write_u32(EFFECT + crate::layout::S1_CELLS_READ, u32::MAX),
            Reason::Line,
        ),
        ("a buffer over a line", |_| fake::write_u64(BLOCK + 8, LINES + 16), Reason::Overlap),
        ("a buffer in the routine's frame", |c| c.x[31] = BUFFERS + 0x420, Reason::Overlap),
        ("the effect's flag in the routine's frame", |c| c.x[31] = EFFECT + 0x2b0, Reason::Overlap),
        ("the routine's frame outside the window", |c| c.x[31] = HEAP + 0x20, Reason::Memory),
        ("a sample buffer not 4-byte aligned", |_| fake::write_u64(BLOCK + 8, BUFFERS + 0x402), Reason::Align),
        ("a delay line not 4-byte aligned", |_| fake::write_u64(EFFECT + 0x350, LINES + 0x3000 + 1), Reason::Align),
        ("a NaN in the level", |_| fake::write(EFFECT + 0x2f8, &f32s(&[f32::NAN])), Reason::Kernel(ffi_bit(0))),
    ];
    for (what, set, why) in cases {
        let mut c = reverb(6);
        set(&mut c);
        let entry = reverb_bytes();
        let regs = snap(&c);
        let had = stats::total_why(Piece::Reverb, why);
        assert_eq!(run("fx.reverb", &mut c), 0, "{what}");
        assert_eq!(reverb_bytes(), entry, "{what}: nothing written");
        assert_eq!(snap(&c), regs);
        assert_eq!(stats::total_why(Piece::Reverb, why), had + 1, "{what}");
    }
    assert!(fake::marks().is_empty());
}

fn ffi_bit(i: u32) -> u32 {
    1 << i
}

// ---- HOS_AB, the float status ----

#[test]
fn hos_ab_runs_the_switchs_off_side_lifted() {
    let _g = test_start(Mode::On);
    fake::set_ab("HOS_NATIVE_FX", Some(0));
    let mut c = emitter();
    assert_eq!(run("fx.emitterAxes", &mut c), 0);
    let mut c = angle(2, 2, 1.0);
    assert_eq!(run("fx.angle", &mut c), 0);
    let mut c = reverb(6);
    let entry = reverb_bytes();
    assert_eq!(run("fx.reverb", &mut c), 0);
    assert_eq!(reverb_bytes(), entry);
    for k in Piece::ALL {
        assert_eq!(stats::total_why(k, Reason::Ab), 1);
    }
    fake::set_ab("HOS_NATIVE_FX", None);
    assert_eq!(run("fx.emitterAxes", &mut emitter()), 1);
}

#[test]
fn under_flush_to_zero_and_any_status_the_hooks_leave_fpsr_as_it_was_and_the_gate_holds() {
    let _g = test_start(Mode::On);
    for fpsr in [0u64, 0x9f, 0x0800_0010] {
        let mut c = emitter();
        (c.fpcr, c.fpsr) = (1 << 24, fpsr);
        assert_eq!(run("fx.emitterAxes", &mut c), 1);
        assert_eq!(c.fpsr, fpsr);
        let mut c = angle(0, 1, 0.5);
        (c.fpcr, c.fpsr) = (1 << 24, fpsr);
        assert_eq!(run("fx.angle", &mut c), 1);
        assert_eq!(c.fpsr, fpsr);
        let mut c = reverb(6);
        (c.fpcr, c.fpsr) = (1 << 24, fpsr);
        assert_eq!(run("fx.reverb", &mut c), i32::from(fast()));
        assert_eq!(c.fpsr, fpsr);
    }
    assert_eq!(stats::total(Piece::Reverb, S::Fz), if fast() { 3 } else { 0 });
    // (default NaN, a rounding mode: the gate)
    for fpcr in [1u64 << 25, 1 << 22] {
        let mut c = emitter();
        c.fpcr = fpcr;
        assert_eq!(run("fx.emitterAxes", &mut c), 0);
        let mut c = angle(0, 1, 0.5);
        c.fpcr = fpcr;
        assert_eq!(run("fx.angle", &mut c), 0);
        let mut c = reverb(6);
        c.fpcr = fpcr;
        assert_eq!(run("fx.reverb", &mut c), 0);
    }
    for k in Piece::ALL {
        assert_eq!(stats::total_why(k, Reason::Gate), 2);
    }
}

// ---- check mode ----

/// The lifted emitter axes, as the stand-in host runs it: the copy and the axes stored, as `want` says.
fn lifted_emitter(want: ([u8; 64], [u8; 80])) {
    fake::add_function(EMITTER_FN, move |_| {
        fake::write(LINK + 0x70, &want.0);
        fake::write(LINK + 0x270, &want.1);
        CallResult { x0: LINK, s0: 0.0, s1: 0.0 }
    });
}

#[test]
fn check_mode_compares_the_emitters_writes_and_catches_a_planted_fault() {
    let _g = test_start(Mode::Check);
    let mut c = emitter();
    let want = emitter_want();
    lifted_emitter(want);
    assert_eq!(run("fx.emitterAxes", &mut c), 1, "the lifted routine ran");
    assert_eq!((stats::total(Piece::Emitter, S::Checked), stats::total(Piece::Emitter, S::Mismatch)), (1, 0));
    // (a kernel with one bit wrong)
    triggers::KERNELS.set(triggers::Kernels {
        emitter: |m, fz| {
            let mut o = triggers::emitter_kernel(m, fz)?;
            o[0x44] ^= 1;
            Some(o)
        },
        ..triggers::Kernels::REAL
    });
    let mut c = emitter();
    fake::write(LINK, &[0u8; 0x300]);
    assert_eq!(run("fx.emitterAxes", &mut c), 1);
    assert_eq!(stats::total(Piece::Emitter, S::Mismatch), 1);
    assert!(
        fake::log_lines().iter().any(|(_, l)| l.contains("MISMATCH") && l.contains("the axes and lengths byte 68"))
    );
    // (a lifted routine that leaves the copy unwritten: a destination from the arguments, compared whatever the answer)
    fake::add_function(EMITTER_FN, move |_| {
        fake::write(LINK + 0x270, &want.1);
        CallResult { x0: LINK, s0: 0.0, s1: 0.0 }
    });
    triggers::KERNELS.set(triggers::Kernels::REAL);
    let mut c = emitter();
    fake::write(LINK, &[0u8; 0x300]);
    assert_eq!(run("fx.emitterAxes", &mut c), 1);
    assert_eq!(stats::total(Piece::Emitter, S::Mismatch), 2);
}

/// A difference a lifted routine leaves: what it is, and how it is made.
type Fault = (&'static str, fn(&mut Ctx));

#[test]
fn check_mode_compares_the_fraction_and_the_callee_saved_registers() {
    let _g = test_start(Mode::Check);
    let c0 = angle(0, 1, 0.5);
    let want = angle_want(&c0).unwrap();
    // (the lifted routine as the stand-in runs it on the whole context: the fraction in v0, the rest of it zero)
    let lifted = move |c: &mut Ctx| c.vreg[0] = [u64::from(want), 0];
    fake::add_ctx_function(ANGLE_FN, lifted);
    let mut c = angle(0, 1, 0.5);
    assert_eq!(run("fx.angle", &mut c), 1);
    assert_eq!((stats::total(Piece::Angle, S::Checked), stats::total(Piece::Angle, S::Mismatch)), (1, 0));
    // (a kernel one ulp off)
    triggers::KERNELS.set(triggers::Kernels {
        angle: |call| triggers::angle_kernel(call).map(|b| b + 1),
        ..triggers::Kernels::REAL
    });
    let mut c = angle(0, 1, 0.5);
    assert_eq!(run("fx.angle", &mut c), 1);
    assert_eq!(stats::total(Piece::Angle, S::Mismatch), 1);
    triggers::KERNELS.set(triggers::Kernels::REAL);
    // (a lifted routine that leaves one more thing otherwise, one at a time: each shows)
    let faults: [Fault; 7] = [
        ("x19", |c| c.x[19] ^= 1),
        ("x29", |c| c.x[29] ^= 1),
        ("SP", |c| c.x[31] -= 16),
        ("the low half of v8", |c| c.vreg[8][0] ^= 1),
        ("the upper half of v0", |c| c.vreg[0][1] = 1),
        ("FPSR", |c| c.fpsr |= 0x10),
        ("FPCR", |c| c.fpcr |= 1 << 24),
    ];
    for (n, (what, fault)) in faults.into_iter().enumerate() {
        fake::add_ctx_function(ANGLE_FN, move |c| {
            lifted(c);
            fault(c);
        });
        let mut c = angle(0, 1, 0.5);
        assert_eq!(run("fx.angle", &mut c), 1);
        assert_eq!(stats::total(Piece::Angle, S::Mismatch), 2 + n as i64, "{what}");
    }
    // (what the routine leaves dead: a scratch register, the flags)
    fake::add_ctx_function(ANGLE_FN, move |c| {
        lifted(c);
        c.x[9] ^= 1;
        c.vreg[16] = [7, 7];
        c.n ^= 1;
    });
    let mut c = angle(0, 1, 0.5);
    assert_eq!(run("fx.angle", &mut c), 1);
    assert_eq!(stats::total(Piece::Angle, S::Mismatch), 8, "dead state not compared");
}

/// A reverb kernel that does the work but drops one write: stage 2's filter state left as it was.
fn reverb_dropping_a_write(k: &ReverbConstants, p: &mut reverb::Plan) -> u32 {
    let keep: [u8; 16] = p.obj.0[0x500..0x510].try_into().unwrap();
    let r = reverb::real_kernel(k, p);
    p.obj.0[0x500..0x510].copy_from_slice(&keep);
    r
}

/// The lifted reverb, as the stand-in host runs it: the bytes `want` says (the object, the buffers, the lines), and
/// then `after`, another thread's write while it ran.
fn lifted_reverb(want: Vec<u8>, after: fn()) {
    fake::add_function(REVERB_FN, move |_| {
        fake::write(EFFECT, &want[..0x610]);
        fake::write(BUFFERS, &want[0x610..0x610 + 0x1800]);
        fake::write(LINES, &want[0x610 + 0x1800..]);
        after();
        CallResult { x0: 0, s0: 0.0, s1: 0.0 }
    });
}

#[test]
fn check_mode_compares_what_the_reverb_writes_and_catches_a_dropped_write() {
    let _g = test_start(Mode::Check);
    if !fast() {
        return below_v3_every_reverb_call_runs_lifted();
    }
    let want = reverb_want(6);
    fresh();
    let mut c = reverb(6);
    lifted_reverb(want.clone(), || {});
    assert_eq!(run("fx.reverb", &mut c), 1);
    assert_eq!(reverb_bytes(), want, "the lifted result kept");
    assert_eq!((stats::total(Piece::Reverb, S::Checked), stats::total(Piece::Reverb, S::Mismatch)), (1, 0));
    reverb::KERNEL.set(reverb_dropping_a_write);
    let mut c = reverb(6);
    assert_eq!(run("fx.reverb", &mut c), 1);
    assert_eq!(stats::total(Piece::Reverb, S::Mismatch), 1);
    assert!(fake::log_lines().iter().any(|(_, l)| l.contains("MISMATCH") && l.contains("the effect's state")));
}

#[test]
fn check_mode_leaves_another_threads_parameter_update_in_place() {
    let _g = test_start(Mode::Check);
    if !fast() {
        return below_v3_every_reverb_call_runs_lifted();
    }
    let want = reverb_want(6);
    fresh();
    // (an active call: the level changed while the lifted routine ran; nothing puts it back, and the call is not
    // compared: its two answers are of different inputs)
    let mut c = reverb(6);
    lifted_reverb(want, || fake::write(EFFECT + 0x2f8, &f32s(&[0.25])));
    assert_eq!(run("fx.reverb", &mut c), 1);
    assert_eq!(fake::read(EFFECT + 0x2f8, 4), f32s(&[0.25]));
    assert_eq!((stats::total(Piece::Reverb, S::Unchecked), stats::total(Piece::Reverb, S::Mismatch)), (1, 0));
    // (an effect that is off: no copy, nothing put back; the update stays, the call compared, no difference)
    let mut c = reverb(6);
    fake::write(EFFECT + 0x2a0, &[0]);
    fake::add_function(REVERB_FN, |_| {
        fake::write(EFFECT + 0x2f8, &f32s(&[0.125]));
        CallResult { x0: 0, s0: 0.0, s1: 0.0 }
    });
    assert_eq!(run("fx.reverb", &mut c), 1);
    assert_eq!(fake::read(EFFECT + 0x2f8, 4), f32s(&[0.125]));
    assert_eq!((stats::total(Piece::Reverb, S::Checked), stats::total(Piece::Reverb, S::Mismatch)), (1, 0));
}

#[test]
fn check_mode_does_not_compare_without_a_lifted_routine() {
    let _g = test_start(Mode::Check);
    let mut c = emitter();
    let link = fake::read(LINK, 0x300);
    assert_eq!(run("fx.emitterAxes", &mut c), 0, "the lifted routine runs on its own");
    assert_eq!(fake::read(LINK, 0x300), link);
    let mut c = reverb(6);
    let entry = reverb_bytes();
    assert_eq!(run("fx.reverb", &mut c), 0);
    assert_eq!(reverb_bytes(), entry, "the kernel's bytes taken back");
    assert_eq!(stats::total(Piece::Emitter, S::Unchecked), 1);
    assert_eq!(stats::total(Piece::Reverb, S::Unchecked), i64::from(fast()));
}

// ---- the build, the kernels' arguments, the trigger declines' reasons ----

#[test]
fn another_game_build_gets_no_callback() {
    let _g = test_start(Mode::On);
    fake::set_build("test", "0123456789abcdef0123456789abcdef01234567");
    assert!(crate::callbacks().is_empty());
    fake::set_build("test", BUILD);
    assert_eq!(crate::callbacks().len(), 1);
}

thread_local! {
    /// What a planted kernel was given for FZ.
    static SEEN_FZ: core::cell::Cell<Option<u32>> = const { core::cell::Cell::new(None) };
}

#[test]
fn each_kernel_is_given_the_guest_threads_fz() {
    let _g = test_start(Mode::On);
    triggers::KERNELS.set(triggers::Kernels {
        emitter: |m, fz| {
            SEEN_FZ.set(Some(fz));
            triggers::emitter_kernel(m, fz)
        },
        angle: |call| {
            SEEN_FZ.set(Some(call.fz as u32));
            triggers::angle_kernel(call)
        },
    });
    reverb::KERNEL.set(|k, p| {
        SEEN_FZ.set(Some(p.fz));
        reverb::real_kernel(k, p)
    });
    for fz in [0u32, 1] {
        SEEN_FZ.set(None);
        let mut c = emitter();
        c.fpcr = u64::from(fz) << 24;
        assert_eq!(run("fx.emitterAxes", &mut c), 1);
        assert_eq!(SEEN_FZ.get(), Some(fz));
        SEEN_FZ.set(None);
        let mut c = angle(0, 1, 0.5);
        c.fpcr = u64::from(fz) << 24;
        assert_eq!(run("fx.angle", &mut c), 1);
        assert_eq!(SEEN_FZ.get(), Some(fz));
        if fast() {
            SEEN_FZ.set(None);
            let mut c = reverb(6);
            c.fpcr = u64::from(fz) << 24;
            assert_eq!(run("fx.reverb", &mut c), 1);
            assert_eq!(SEEN_FZ.get(), Some(fz));
        }
    }
}

#[test]
fn the_trigger_declines_keep_their_reasons() {
    let _g = test_start(Mode::On);
    // (an axis number above 2; a NaN in the listener's frame; a subnormal in the emitter's matrix; the angle
    // routine's frame outside the window)
    assert_eq!(run("fx.angle", &mut angle(0, 3, 0.5)), 0);
    let mut c = angle(0, 1, 0.5);
    fake::write(FRAME + 4, &f32s(&[f32::NAN]));
    assert_eq!(run("fx.angle", &mut c), 0);
    let mut c = emitter();
    fake::write(MATRIX + 4, &1u32.to_le_bytes());
    assert_eq!(run("fx.emitterAxes", &mut c), 0);
    let mut c = angle(0, 1, 0.5);
    c.x[31] = HEAP + 0x20;
    assert_eq!(run("fx.angle", &mut c), 0);
    assert_eq!(stats::total_why(Piece::Angle, Reason::Axis), 1);
    assert_eq!(stats::total_why(Piece::Angle, Reason::NonFinite), 1);
    assert_eq!(stats::total_why(Piece::Angle, Reason::Memory), 1);
    assert_eq!(stats::total_why(Piece::Emitter, Reason::Declined), 1);
    crate::end();
    let lines: Vec<String> = fake::log_lines().into_iter().map(|(_, l)| l).collect();
    // (the angle fraction is unwired: its counts are kept, not logged)
    assert!(!lines.iter().any(|l| l.contains("angle fraction")));
    let emitter = lines.iter().find(|l| l.starts_with("fx declines emitter axes")).expect("the emitter's line");
    assert!(emitter.contains("kernel: outside its ordinary domain"), "{emitter}");
}

// ---- patched code ----

/// A build's patch ranges as the host publishes them (`None`: unknown).
type Writes = Option<Vec<(u64, u64)>>;

/// The build's patch ranges published as `writes`, and the piece asked again.
fn publish(writes: Writes, code: &Stock) {
    host_sys::info::set_exefs_writes(writes);
    code.forget();
}

/// The ranges a piece is tried under, and whether it answers: a patch of the last byte of its last span (patched), no
/// ranges (an older build: unknown), none written (stock).
fn patch_cases(code: &Stock) -> [(Writes, bool); 3] {
    let &(a, n) = code.spans().last().unwrap();
    let last = a + n - 1;
    [(Some(vec![(last, last + 1)]), false), (None, false), (Some(vec![]), true)]
}

#[test]
fn patched_or_unknown_code_leaves_the_trigger_calls_to_the_lifted_code() {
    let _g = test_start(Mode::On);
    for (writes, answers) in patch_cases(&triggers::EMITTER_STOCK) {
        fresh();
        let mut c = emitter();
        publish(writes, &triggers::EMITTER_STOCK);
        let before = snap(&c);
        assert_eq!(run("fx.emitterAxes", &mut c), i32::from(answers));
        assert_eq!(snap(&c), before, "every register as it was");
        if !answers {
            assert_eq!(fake::read(LINK, 0x300), [0u8; 0x300], "nothing written");
            assert!(fake::marks().is_empty());
        }
    }
    for (writes, answers) in patch_cases(&triggers::ANGLE_STOCK) {
        fresh();
        let mut c = angle(0, 1, 0.5);
        publish(writes, &triggers::ANGLE_STOCK);
        let mut before = snap(&c);
        if answers {
            before.vreg[0] = [u64::from(angle_want(&c).unwrap()), 0];
        }
        assert_eq!(run("fx.angle", &mut c), i32::from(answers));
        assert_eq!(snap(&c), before, "declined: v0 too as it was");
        assert!(fake::marks().is_empty());
    }
    for k in [Piece::Emitter, Piece::Angle] {
        assert_eq!((stats::total(k, S::Native), stats::total_why(k, Reason::Patched)), (1, 2), "{}", k.name());
    }
    crate::end();
    let lines: Vec<String> = fake::log_lines().into_iter().map(|(_, l)| l).collect();
    assert!(
        lines.iter().any(|l| l.starts_with("fx declines emitter axes") && l.contains("patched or unknown code")),
        "{lines:?}"
    );
}

#[test]
fn check_mode_leaves_patched_code_to_the_lifted_code_uncompared() {
    let _g = test_start(Mode::Check);
    let mut c = emitter();
    lifted_emitter(emitter_want());
    let (a, n) = EMITTER_CODE[0];
    publish(Some(vec![(a + n - 1, a + n)]), &triggers::EMITTER_STOCK);
    assert_eq!(run("fx.emitterAxes", &mut c), 0, "the lifted routine runs on its own");
    assert_eq!(fake::read(LINK, 0x300), [0u8; 0x300], "not run from the hook");
    assert_eq!(stats::total(Piece::Emitter, S::Checked), 0);
    assert_eq!(stats::total_why(Piece::Emitter, Reason::Patched), 1);
}

#[test]
fn patched_or_unknown_code_leaves_the_reverb_call_to_the_lifted_code() {
    let _g = test_start(Mode::On);
    assert_eq!(reverb::STOCK.spans(), REVERB_CODE, "the routine and its helper");
    for (writes, answers) in patch_cases(&reverb::STOCK) {
        fresh();
        let mut c = reverb(6);
        publish(writes, &reverb::STOCK);
        let entry = reverb_bytes();
        let before = snap(&c);
        // (below AVX2 and FMA the stock call runs lifted too, for the kernel's reason)
        assert_eq!(run("fx.reverb", &mut c), i32::from(answers && fast()));
        assert_eq!(snap(&c), before, "every register as it was");
        if !answers {
            assert_eq!(reverb_bytes(), entry, "nothing written");
            assert!(fake::marks().is_empty());
        }
    }
    assert_eq!(stats::total_why(Piece::Reverb, Reason::Patched), 2);
    // (a patch of the helper's first byte: the helper is the reverb's code too)
    let mut c = reverb(6);
    publish(Some(vec![(REVERB_CODE[1].0, REVERB_CODE[1].0 + 1)]), &reverb::STOCK);
    assert_eq!(run("fx.reverb", &mut c), 0);
    assert_eq!(stats::total_why(Piece::Reverb, Reason::Patched), 3);
}

// ---- the counts ----

#[test]
fn the_close_logs_the_counts_and_a_declines_line_a_piece() {
    let _g = test_start(Mode::On);
    assert_eq!(run("fx.emitterAxes", &mut emitter()), 1);
    assert_eq!(run("fx.angle", &mut angle(3, 0, 0.5)), 0);
    crate::end();
    let lines: Vec<String> = fake::log_lines().into_iter().map(|(_, l)| l).collect();
    let counts = lines.iter().find(|l| l.starts_with("fx (HOS_NATIVE_FX=1)")).expect("the count line");
    assert!(counts.contains("emitter axes f_8012ba70: calls 1, native 1"), "{counts}");
    assert!(lines.iter().any(|l| l.starts_with("fx declines emitter axes f_8012ba70")));
    // (the unwired pieces have no part in either)
    assert!(!lines.iter().any(|l| l.contains("reverb") || l.contains("angle fraction")));
}

#[test]
fn short_lived_workers_leave_exact_totals() {
    let _g = test_start(Mode::On);
    let threads: Vec<_> = (0..8)
        .map(|_| {
            std::thread::spawn(|| {
                for _ in 0..3 {
                    stats::trigger_done(Piece::Angle, Ok(()), 1);
                    stats::trigger_done(Piece::Angle, Err(Reason::Gate), 0);
                }
            })
        })
        .collect();
    for t in threads {
        t.join().unwrap();
    }
    // (each worker's six calls went into the totals when it ended)
    assert_eq!(stats::total(Piece::Angle, S::Calls), 48);
    assert_eq!(stats::total(Piece::Angle, S::Native), 24);
    assert_eq!(stats::total(Piece::Angle, S::Fz), 24);
    assert_eq!(stats::total(Piece::Angle, S::Lifted), 24);
    assert_eq!(stats::total_why(Piece::Angle, Reason::Gate), 24);
}

#[test]
fn a_worker_adds_its_calls_at_its_256th_call() {
    let _g = test_start(Mode::On);
    let (ready, wait_for_calls) = std::sync::mpsc::channel();
    let (stop, wait_for_stop) = std::sync::mpsc::channel();
    let worker = std::thread::spawn(move || {
        for n in 1..=300 {
            stats::trigger_done(Piece::Emitter, Ok(()), 0);
            if n == 255 || n == 256 || n == 300 {
                ready.send(()).unwrap();
                wait_for_stop.recv().unwrap();
            }
        }
    });
    let mut seen = Vec::new();
    for _ in 0..3 {
        wait_for_calls.recv().unwrap();
        seen.push(stats::total(Piece::Emitter, S::Calls));
        stop.send(()).unwrap();
    }
    worker.join().unwrap();
    seen.push(stats::total(Piece::Emitter, S::Calls));
    assert_eq!(seen, [0, 256, 256, 300]);
}

#[test]
fn end_counts_live_and_finished_workers_once() {
    let _g = test_start(Mode::Check);
    // A worker that has ended: its call went into the totals when it did.
    std::thread::spawn(|| stats::trigger_done(Piece::Emitter, Ok(()), 1)).join().unwrap();
    let (ready, wait_for_call) = std::sync::mpsc::channel();
    let (stop, wait_for_stop) = std::sync::mpsc::channel();
    // A worker still running at the first close: a compared call that mismatched.
    let worker = std::thread::spawn(move || {
        stats::count(Piece::Emitter, S::Calls, 1);
        stats::count(Piece::Emitter, S::Native, 1);
        stats::count(Piece::Emitter, S::Checked, 1);
        stats::mismatch(Piece::Emitter, "a planted difference");
        stats::call_done();
        ready.send(()).unwrap();
        wait_for_stop.recv().unwrap();
    });
    wait_for_call.recv().unwrap();
    crate::end();
    stop.send(()).unwrap();
    worker.join().unwrap();
    crate::end();
    // Each thread adds its counts to the totals every 256 calls and when it ends, with no lock, and a mismatch at once:
    // the first close has the ended worker's call and the running one's mismatch, the second the running one's call too,
    // each once.
    let lines = fake::log_lines();
    let with = |text: &str| lines.iter().filter(|(_, line)| line.contains(text)).count();
    let emitter = "emitter axes f_8012ba70: calls";
    assert_eq!(
        with(&format!("{emitter} 1, native 1, under FZ 1, lifted 0, compared 0, not compared 0, MISMATCHES 1;")),
        1
    );
    assert_eq!(
        with(&format!("{emitter} 2, native 2, under FZ 1, lifted 0, compared 1, not compared 0, MISMATCHES 1;")),
        1
    );
    assert_eq!(with("MISMATCHES in all 1"), 2);
}

// ---- the float control ----

thread_local! {
    /// The MXCSR the last planted kernel below was entered at.
    static SEEN_WORD: core::cell::Cell<u32> = const { core::cell::Cell::new(0) };
}

/// The test thread's MXCSR at a word until dropped; its own put back then (after a failed assert too).
#[cfg(target_arch = "x86_64")]
struct AtWord(u32);

#[cfg(target_arch = "x86_64")]
impl AtWord {
    fn set(word: u32) -> Self {
        let own = native_hook::fp::mxcsr();
        // SAFETY: a valid word; the thread's own is put back on drop.
        unsafe { native_hook::fp::set_mxcsr(word) };
        Self(own)
    }
}

#[cfg(target_arch = "x86_64")]
impl Drop for AtWord {
    fn drop(&mut self) {
        // SAFETY: the word this thread had.
        unsafe { native_hook::fp::set_mxcsr(self.0) };
    }
}

#[cfg(target_arch = "x86_64")]
#[test]
fn on_a_game_threads_float_control_both_kernels_run_at_their_proofs_and_the_callers_comes_back() {
    use native_hook::fp::{DEFAULT, mxcsr};
    // a game thread under FZ since #2235: FTZ and DAZ, with a flag (precision) raised
    const GAME: u32 = 0x9FC0 | 0x20;
    let _g = test_start(Mode::On);
    triggers::KERNELS.set(triggers::Kernels {
        emitter: |m, fz| {
            SEEN_WORD.set(native_hook::fp::mxcsr());
            triggers::emitter_kernel(m, fz)
        },
        angle: |call| {
            SEEN_WORD.set(native_hook::fp::mxcsr());
            triggers::angle_kernel(call)
        },
    });
    for (site, call) in [("fx.emitterAxes", emitter as fn() -> Ctx), ("fx.angle", || angle(0, 1, 0.5))] {
        let mut got = Vec::new();
        for word in [DEFAULT, GAME] {
            let mut c = call();
            c.fpcr = 1 << 24; // (FZ, as the game runs)
            fake::write(LINK, &[0u8; 0x300]);
            SEEN_WORD.set(0);
            let at = AtWord::set(word);
            let answered = run(site, &mut c);
            let after = mxcsr();
            drop(at);
            assert_eq!((answered, after), (1, word), "{site}: answered, the caller's word back");
            assert_eq!(SEEN_WORD.get(), DEFAULT | (word & 0x3f), "{site}: the kernel entered at the default");
            got.push((snap(&c), fake::read(LINK, 0x300)));
        }
        assert!(got[0] == got[1], "{site}: the same answer and bytes at {GAME:#x} as at {DEFAULT:#x}");
    }
    // check mode: the kernel at the default, the lifted routine at the thread's word, the two equal
    crate::MODE.store(Mode::Check as u8, Relaxed);
    let want = emitter_want();
    let lifted_at = std::rc::Rc::new(core::cell::Cell::new(0));
    let l = lifted_at.clone();
    fake::add_function(EMITTER_FN, move |_| {
        l.set(mxcsr());
        fake::write(LINK + 0x70, &want.0);
        fake::write(LINK + 0x270, &want.1);
        CallResult { x0: LINK, s0: 0.0, s1: 0.0 }
    });
    let mut c = emitter();
    c.fpcr = 1 << 24;
    fake::write(LINK, &[0u8; 0x300]);
    SEEN_WORD.set(0);
    let at = AtWord::set(GAME);
    assert_eq!(run("fx.emitterAxes", &mut c), 1);
    let after = mxcsr();
    drop(at);
    assert_eq!((after, SEEN_WORD.get(), lifted_at.get()), (GAME, DEFAULT | 0x20, GAME));
    assert_eq!((stats::total(Piece::Emitter, S::Checked), stats::total(Piece::Emitter, S::Mismatch)), (1, 0));
}
