//! The hooks on the stand-in host, game-free: which callbacks the switch installs, what each hook writes and hands back
//! against its kernel run on the same bytes, the declines and their reasons, check mode's compare (and planted faults
//! it must catch), `HOS_AB`, and the counts' lines. The data are made up (plain values: unit rows, small angles, short
//! curves); guest memory sits at 64 GB and just below the window's top (2^39), as the game's heap and stacks do. The
//! kernels' exactness against the game's routines is held offline, in an Arm emulator: it needs the game.

use core::ffi::c_int;
use core::sync::atomic::Ordering::Relaxed;

use game_sites::{Handler, SiteId};
use host_sys::Ctx;
use host_sys::fake;

use crate::ffi::{self, BonesCall, BonesResult, CurvesPlan, WorldCall, WorldOut};
use crate::layout::{
    BLEND_FN, BLEND_QUAT_FN, BONES_CODE, BONES_FN, COS_COEF_CELL, CURVES_CODE, CURVES_FN, PALETTE_CODE, ROT_ROWS_CODE,
    ROT_ROWS_FN, SIN_COEF_CELL, SINCOS_CELL, WORLD_CODE, WORLD_FN,
};
use crate::stats::{self, Piece, Reason, S};
use crate::{Mode, bones, curves, palette, rotations, test_start, world};

/// The heap's start (64 GB): the data.
const HEAP: u64 = 1 << 36;
/// Just below the window's top (2^39): the outputs of the palette, the world and the bone matrices.
const TOP: u64 = (1 << 39) - 0x1_0000;

const BLENDER: u64 = HEAP;
const RESULT: u64 = HEAP + 0x100;
const RECORDS: u64 = HEAP + 0x200;
const BONE: u64 = 2;
const RECORD: u64 = RECORDS + 0x50 * BONE;
const SINCOS: u64 = HEAP + 0x1000;
const SIN_COEF: u64 = HEAP + 0x2000;
const COS_COEF: u64 = HEAP + 0x2040;
const ROWS: u64 = HEAP + 0x2100;

const ANIM: u64 = HEAP + 0x3000;
const CURVES: u64 = HEAP + 0x3100;
const KEYS: u64 = HEAP + 0x3200;
const VALUES: u64 = HEAP + 0x3300;
const CACHE: u64 = HEAP + 0x3400;

const OBJ: u64 = HEAP + 0x4000;
const RES: u64 = HEAP + 0x4100;
const INDICES: u64 = HEAP + 0x4200;
const INV_BIND: u64 = HEAP + 0x4300;
const PAL_WORLD: u64 = HEAP + 0x4400;
const PALETTE: u64 = TOP + 0x100;

const POSE: u64 = HEAP + 0x5000;
const SKEL: u64 = HEAP + 0x5100;
const BONE_RECS: u64 = HEAP + 0x5200;
const LOCAL: u64 = HEAP + 0x5400;
const WORLD: u64 = TOP + 0x1000;

const HEADER: u64 = HEAP + 0x6000;

/// The stack pointer at a call (the 4 KiB below it are the routines' frames); the first address outside the guest
/// window (2^39), where nothing can be mapped.
const SP: u64 = TOP + 0x8000;
const OUTSIDE: u64 = 1 << 39;
const INPUTS: u64 = HEAP + 0x6100;
const OUTPUTS: u64 = TOP + 0x2000;

/// The pieces measured slower than `main`'s lift (#2235) and left unwired: their hooks are tested, not installed.
const UNWIRED: [&str; 7] = [
    "animation.blend",
    "animation.blendQuat",
    "animation.rotRows",
    "animation.curves",
    "animation.palette",
    "animation.paletteEnd",
    "animation.world",
];

/// The site's callback run on `c`, as the hook would.
fn run(site: &str, c: &mut Ctx) -> i32 {
    // Unwired kernels still run through the hook and check-mode tests. These callbacks
    // read the guest context alone, so any placed site can supply their test context.
    let unwired: Option<game_sites::SiteFn> = match site {
        "animation.blend" => Some(rotations::on_blend),
        "animation.blendQuat" => Some(rotations::on_blend_quat),
        "animation.rotRows" => Some(rotations::on_rot_rows),
        "animation.curves" => Some(curves::on_curves),
        "animation.palette" => Some(palette::on_palette),
        "animation.paletteEnd" => Some(palette::on_palette_end),
        "animation.world" => Some(world::on_world),
        _ => None,
    };
    if let Some(f) = unwired {
        return Handler::Fn(f).run_for_test(SiteId::by_name("animation.bones").expect("bones site"), c);
    }
    let f = crate::callbacks().into_iter().find(|(s, _)| *s == site).unwrap_or_else(|| panic!("{site}: no callback")).1;
    Handler::Fn(f).run_for_test(SiteId::by_name(site).expect("a site of the table"), c)
}

fn f32s(v: &[f32]) -> Vec<u8> {
    v.iter().flat_map(|f| f.to_le_bytes()).collect()
}

/// The memory every piece reads, made up: the two data areas and the library's cells (pointing into the heap).
fn world_of_data() {
    if host_sys::mem::range(HEAP, 1).is_none() {
        fake::map(HEAP, 0x1_0000);
        fake::map(TOP, 0x1_0000);
        fake::map(SINCOS_CELL & !0xfff, 0x1000);
        fake::map(SIN_COEF_CELL & !0xfff, 0x1000);
    }
    fake::write_u64(SINCOS_CELL, SINCOS);
    fake::write_u64(SIN_COEF_CELL, SIN_COEF);
    fake::write_u64(COS_COEF_CELL, COS_COEF);
    // the sine table: every entry (cosine, sine, their steps)
    let entry = f32s(&[0.75, 0.5, -0.125, 0.25]);
    fake::write(SINCOS, &entry.repeat(256));
    fake::write(SIN_COEF, &f32s(&[2.5e-8, 2.75e-6, 1.98e-4, 8.33e-3, 1.67e-1]));
    fake::write(COS_COEF, &f32s(&[2.0e-9, 2.48e-7, 2.48e-5, 1.39e-3, 4.17e-2]));
}

/// A blend's call: the result (angles, or a quaternion when `quat`), the record of bone 2, weight 0.5.
fn blend(quat: bool) -> Ctx {
    world_of_data();
    fake::write(BLENDER, &[0u8; 16]);
    let flags: u32 = if quat { 0x0010_0000 } else { 0 };
    fake::write_u32(RESULT, flags);
    fake::write(RESULT + 4, &f32s(&[1.0, 1.25, 1.5, 0.5, -2.0, 3.0, 0.0]));
    let rot = if quat { [0.5, 0.5, 0.5, 0.5] } else { [0.1, 0.2, 0.3, 0.0] };
    fake::write(RESULT + 0x20, &f32s(&rot));
    fake::write(RECORD, &f32s(&[1.0, 2.0, 3.0, 0.0, 0.5, 0.25, 0.125, 0.0, 1.0, 0.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0]));
    fake::write_u32(RECORD + 0x40, 0x00f0_0000);
    fake::write(RECORD + 0x44, &f32s(&[0.5]));
    let mut c = Ctx::zeroed();
    c.x[31] = SP;
    (c.x[0], c.x[1], c.x[2], c.x[3]) = (BLENDER, RECORDS, RESULT, BONE);
    c.vreg[0] = [u64::from(0.5f32.to_bits()), 0];
    for r in 19..29 {
        c.x[r] = 0x1900 + r as u64;
    }
    c
}

/// A blend kernel on the stand-in's bytes: the record it would leave (`None`: declined).
fn blend_kernel(quat: bool) -> Option<Vec<u8>> {
    let (res, mut rec, table) = (fake::read(RESULT, 0x30), fake::read(RECORD, 0x48), fake::read(SINCOS, 4096));
    let k = if quat { ffi::anim_blend_quat } else { ffi::anim_blend_euler };
    // SAFETY: host copies of the sizes the kernel reads and writes.
    let done = unsafe { k(res.as_ptr(), rec.as_mut_ptr(), table.as_ptr(), 0.5) };
    (done != 0).then_some(rec)
}

/// The rotation rows' call: the result's quaternion (or angles when `!quat`), the rows at ROWS.
fn rows(quat: bool) -> Ctx {
    world_of_data();
    fake::write_u32(RESULT, if quat { 0x0020_0000 } else { 0 });
    let rot = if quat { [0.5, -0.5, 0.5, 0.5] } else { [0.25, -0.5, 1.0, 0.0] };
    fake::write(RESULT + 0x20, &f32s(&rot));
    fake::write(ROWS, &[0xaa; 48]);
    let mut c = Ctx::zeroed();
    c.x[31] = SP;
    (c.x[0], c.x[1]) = (ROWS, RESULT);
    c
}

fn rows_kernel() -> Option<Vec<u8>> {
    let (res, sc, cc) = (fake::read(RESULT, 0x30), fake::read(SIN_COEF, 20), fake::read(COS_COEF, 20));
    let mut out = vec![0u8; 48];
    // SAFETY: host copies of the sizes the kernel reads and writes.
    let done = unsafe { ffi::anim_rot_rows(res.as_ptr(), out.as_mut_ptr(), sc.as_ptr(), cc.as_ptr()) };
    (done != 0).then_some(out)
}

/// One bone's curves: one curve of one key a frame (four float keys 0, 1, 2, 3 over frames 0 to 3), at `frame`.
fn curves_call(frame: f32) -> Ctx {
    world_of_data();
    fake::write(ANIM, &[0u8; 0x30]);
    fake::write_u64(ANIM + 8, CURVES);
    fake::write(ANIM + 0x2e, &[1]);
    let mut curve = vec![0u8; 0x30];
    curve[0..8].copy_from_slice(&KEYS.to_le_bytes()); // (the frames: not read by a curve of one key a frame)
    curve[8..16].copy_from_slice(&KEYS.to_le_bytes());
    curve[0x10..0x12].copy_from_slice(&0x4020u16.to_le_bytes()); // (the generic path, one key a frame)
    curve[0x12..0x14].copy_from_slice(&4u16.to_le_bytes());
    curve[0x14..0x18].copy_from_slice(&8u32.to_le_bytes());
    curve[0x18..0x20].copy_from_slice(&f32s(&[0.0, 3.0]));
    fake::write(CURVES, &curve);
    fake::write(KEYS, &f32s(&[0.0, 1.0, 2.0, 3.0]));
    fake::write(VALUES, &[0x55; 16]);
    fake::write(CACHE, &[0u8; 32]);
    let mut c = Ctx::zeroed();
    c.x[31] = SP;
    (c.x[0], c.x[1], c.x[2]) = (ANIM, VALUES, CACHE);
    c.vreg[0] = [u64::from(frame.to_bits()), 0];
    c
}

/// A model's palette: one smooth entry and one rigid one, both of bone 1; the palette's buffer near 2^39.
fn palette_call() -> Ctx {
    world_of_data();
    fake::write_u64(OBJ, RES);
    fake::write_u64(OBJ + 0x20, PAL_WORLD);
    fake::write_u64(RES + 0x18, INDICES);
    fake::write_u64(RES + 0x20, INV_BIND);
    fake::write(RES + 0x3a, &[1, 0, 1, 0]);
    fake::write(INDICES, &[1, 0, 1, 0]);
    fake::write(INV_BIND, &f32s(&[1.0, 0.0, 0.0, -1.5, 0.0, 1.0, 0.0, 2.0, 0.0, 0.0, 1.0, 0.25]));
    let world = [0.0, 1.0, 0.0, 0.0, -1.0, 0.0, 0.0, 0.0, 0.0, 0.0, 1.0, 0.0, 4.0, 5.0, 6.0, 1.0];
    fake::write(PAL_WORLD + 64, &f32s(&world));
    fake::write(PALETTE, &[0xcc; 96]);
    let mut c = Ctx::zeroed();
    c.x[31] = SP;
    (c.x[0], c.x[19], c.x[20]) = (PALETTE, OBJ, 0xffff_fffe);
    (c.x[29], c.x[31]) = (TOP + 0x8000, TOP + 0x7fe0);
    c
}

fn palette_kernel() -> Option<Vec<u8>> {
    let mut scratch = vec![0u8; 1024 * 48];
    let mut bytes = 0u32;
    let done = palette::real_kernel(OBJ, PALETTE, scratch.as_mut_ptr(), scratch.len(), &mut bytes);
    (done != 0).then(|| scratch[..bytes as usize].to_vec())
}

/// A pose of two bones: bone 1's parent is bone 0 (an identity world matrix); bone 1's local record a quarter turn,
/// a translation and unit scale. The call does bone 1 (first 1, end 2), as the game's does.
fn world_call() -> Ctx {
    world_of_data();
    fake::write_u64(POSE, SKEL);
    fake::write_u64(POSE + 0x18, LOCAL);
    fake::write_u64(POSE + 0x20, WORLD);
    fake::write_u64(SKEL + 0x10, BONE_RECS);
    fake::write(BONE_RECS + 0x58 + 0x22, &[0, 0]);
    let mut rec = vec![0u8; 0x60];
    rec[0x10..0x20].copy_from_slice(&f32s(&[1.0, 1.0, 1.0, 0.0]));
    rec[0x20..0x50].copy_from_slice(&f32s(&[0.0, -1.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 0.0, 0.0, 1.0, 0.0]));
    rec[0x50..0x60].copy_from_slice(&f32s(&[1.0, 2.0, 3.0, 1.0]));
    fake::write(LOCAL + 0x60, &rec);
    let id = [1.0, 0.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.5, 0.25, 0.0, 1.0];
    fake::write(WORLD, &f32s(&id));
    fake::write(WORLD + 64, &[0x77; 64]);
    let mut c = Ctx::zeroed();
    c.x[31] = SP;
    (c.x[0], c.x[1], c.x[2]) = (POSE, 1, 2);
    c
}

fn world_kernel(fz: c_int) -> Option<Vec<u8>> {
    let call = WorldCall { pose: POSE, first: 1, end: 2, fz, range: crate::range, store: crate::store };
    // SAFETY: zeroed integers and bytes: a valid answer to fill.
    let mut o = unsafe { Box::<WorldOut>::new_zeroed().assume_init() };
    let mut why: c_int = 0;
    let done = world::real_kernel(&call, &raw mut *o, &mut why);
    (done != 0).then(|| o.data[..o.bytes as usize].to_vec())
}

/// A pose header of two records, the two-row way: record 0 a unit turn (rows x and y), record 1 skipped (weight 0).
fn bones_call() -> Ctx {
    world_of_data();
    fake::write_u64(HEADER, INPUTS);
    fake::write(HEADER + 8, &[0, 0, 2, 0, 0, 0]);
    let mut rec = vec![0u8; 80];
    rec[0..0x10].copy_from_slice(&f32s(&[1.0, 1.0, 1.0, 0.0]));
    rec[0x10..0x20].copy_from_slice(&f32s(&[0.5, -1.0, 2.0, 0.0]));
    rec[0x20..0x40].copy_from_slice(&f32s(&[0.6, 0.8, 0.0, 0.0, -0.8, 0.6, 0.0, 0.0]));
    rec[0x40..0x44].copy_from_slice(&0u32.to_le_bytes());
    rec[0x44..0x48].copy_from_slice(&1.0f32.to_le_bytes());
    fake::write(INPUTS, &rec);
    rec[0x44..0x48].copy_from_slice(&0.0f32.to_le_bytes());
    fake::write(INPUTS + 80, &rec);
    fake::write(OUTPUTS, &[0x33; 192]);
    let mut c = Ctx::zeroed();
    c.x[31] = SP;
    (c.x[0], c.x[1]) = (HEADER, OUTPUTS);
    c
}

fn bones_kernel() -> Option<Vec<u8>> {
    let mut scratch = vec![0u8; 96 * 256];
    let call = BonesCall {
        pose: HEADER,
        out: OUTPUTS,
        fz: 0,
        range: crate::range_const,
        store: crate::store_ok,
        scratch: scratch.as_mut_ptr(),
        room: scratch.len(),
    };
    let mut res = BonesResult::default();
    let mut why: c_int = 0;
    let done = bones::real_kernel(&call, &mut res, &mut why);
    (done != 0).then(|| scratch[..res.bytes as usize].to_vec())
}

/// What of a context a test compares (`Ctx` is no `Clone`).
struct Snap {
    x: [u64; 32],
    vreg: [[u64; 2]; 32],
    fpsr: u64,
    n: u8,
    z: u8,
}

fn snap(c: &Ctx) -> Snap {
    Snap { x: c.x, vreg: c.vreg, fpsr: c.fpsr, n: c.n, z: c.z }
}

/// Nothing handed back but `x0` as given (the registers, the flags and FPSR as at entry).
fn assert_untouched(c: &Ctx, entry: &Snap, x0: u64) {
    assert_eq!(c.x[0], x0);
    assert_eq!((&c.x[1..], c.vreg, c.fpsr, c.n, c.z), (&entry.x[1..], entry.vreg, entry.fpsr, entry.n, entry.z));
}

#[test]
fn the_switch_decides_the_callbacks() {
    let _g = test_start(Mode::Off);
    assert!(crate::callbacks().is_empty(), "HOS_NATIVE_ANIMATION=0: no hook");
    crate::MODE.store(Mode::On as u8, Relaxed);
    let on: Vec<&str> = crate::callbacks().iter().map(|(s, _)| *s).collect();
    assert_eq!(on, ["animation.bones"]);
    // the unwired pieces (slower than the lift): no callback, no site
    for site in UNWIRED {
        assert!(SiteId::by_name(site).is_none(), "{site}: unwired, no site");
    }
    crate::MODE.store(Mode::Check as u8, Relaxed);
    let mut check: Vec<&str> = crate::callbacks().iter().map(|(s, _)| *s).collect();
    // every animation site of the table has its callback, and every callback names a site of the table
    let mut table: Vec<&str> = SiteId::all().map(SiteId::name).filter(|n| n.starts_with("animation.")).collect();
    table.sort_unstable();
    check.sort_unstable();
    assert_eq!(table, check);
    assert_eq!(check, ["animation.bones"], "check mode installs no compare of an unwired piece");
}

#[test]
fn the_mode_is_read_by_the_switches_rule() {
    let _g = test_start(Mode::On);
    for (v, m) in [("0", Mode::Off), ("off", Mode::Off), ("No", Mode::Off), ("", Mode::Off), ("1", Mode::On)] {
        fake::set_switch("HOS_NATIVE_ANIMATION", v);
        assert_eq!(crate::read_mode(), m, "{v:?}");
    }
    for v in ["check", "Check"] {
        fake::set_switch("HOS_NATIVE_ANIMATION", v);
        assert_eq!(crate::read_mode(), Mode::Check);
    }
}

#[test]
fn a_blend_stores_the_kernels_record_and_returns() {
    let _g = test_start(Mode::On);
    if !ffi::kernels_fma() {
        return; // (without_fma_these_kernels_decline_every_call)
    }
    for (quat, site) in [(false, "animation.blend"), (true, "animation.blendQuat"), (false, "animation.blendQuat")] {
        let mut c = blend(quat);
        let want = blend_kernel(quat).expect("the kernel does this call");
        let entry = snap(&c);
        assert_eq!(run(site, &mut c), 1, "{site}: done, the routine returns at once");
        assert_eq!(fake::read(RECORD, 0x48), want, "{site}");
        assert_eq!(fake::read(RECORD + 0x48, 8), vec![0; 8], "the record's last 8 bytes untouched");
        assert_untouched(&c, &entry, BLENDER);
    }
    assert_eq!(fake::marks(), vec![(RECORD, 0x48); 3], "stored and marked");
    assert_eq!((stats::total(Piece::Blend, S::Native), stats::total(Piece::BlendQuat, S::Native)), (1, 2));
}

#[test]
fn a_blend_declined_writes_nothing() {
    let _g = test_start(Mode::On);
    if !ffi::kernels_fma() {
        return; // (without_fma_these_kernels_decline_every_call)
    }
    let mut c = blend(false);
    let rec = fake::read(RECORD, 0x48);
    let entry = snap(&c);
    fake::write(BLENDER + 0xc, &[1]); // (the multiplicative scale mode)
    assert_eq!(run("animation.blend", &mut c), 0);
    fake::write(BLENDER + 0xc, &[0]);
    c.fpcr = 1 << 22; // (round towards plus infinity)
    assert_eq!(run("animation.blend", &mut c), 0);
    c.fpcr = 1 << 24; // (FZ alone: open)
    c.x[2] = RECORD + 0x40; // (the result over the record)
    assert_eq!(run("animation.blend", &mut c), 0);
    c.x[2] = RESULT;
    fake::write(RESULT + 0x20, &f32s(&[f32::NAN])); // (an angle the spec declines)
    assert_eq!(run("animation.blend", &mut c), 0);
    fake::write(RESULT + 0x20, &f32s(&[0.1]));
    c.x[1] = OUTSIDE; // (records outside the window)
    assert_eq!(run("animation.blend", &mut c), 0);
    assert_eq!(fake::read(RECORD, 0x48), rec);
    assert!(fake::marks().is_empty());
    c.x[1] = RECORDS;
    c.fpcr = 0;
    assert_untouched(&c, &entry, BLENDER);
    // the quaternion blend declines alike
    let mut c = blend(true);
    fake::write(BLENDER + 0xc, &[0x41]);
    assert_eq!(run("animation.blendQuat", &mut c), 0);
    assert_eq!(fake::read(RECORD, 0x48), rec);
    assert_eq!(stats::total_why(Piece::BlendQuat, Reason::Multiply), 1);
    let why = |r| stats::total_why(Piece::Blend, r);
    assert_eq!(stats::total(Piece::Blend, S::Lifted), 5);
    assert_eq!((why(Reason::Multiply), why(Reason::Gate), why(Reason::Overlap)), (1, 1, 1));
    assert_eq!((why(Reason::Kernel(0)), why(Reason::Range)), (1, 1));
}

#[test]
fn unreadable_coefficient_pair_declines_before_returning_or_storing_rows() {
    let _g = test_start(Mode::On);
    fake::map(RESULT, ffi::BLEND_RESULT);
    fake::map(ROWS, ffi::ROWS_BYTES);
    fake::map(SIN_COEF_CELL, 8);
    let mut c = Ctx::zeroed();
    c.x[0] = ROWS;
    c.x[1] = RESULT;
    let before = fake::read(ROWS, ffi::ROWS_BYTES);
    assert_eq!(run("animation.rotRows", &mut c), 0);
    assert_eq!(stats::total_why(Piece::RotRows, Reason::Range), 1);
    assert_eq!(c.x[0], ROWS);
    assert_eq!(fake::read(ROWS, ffi::ROWS_BYTES), before);
    assert!(fake::marks().is_empty());
}

#[test]
fn the_rotation_rows_store_and_return_one() {
    let _g = test_start(Mode::On);
    if !ffi::kernels_fma() {
        return; // (without_fma_these_kernels_decline_every_call)
    }
    for quat in [true, false] {
        let mut c = rows(quat);
        let want = rows_kernel().expect("the kernel does this call");
        let entry = snap(&c);
        assert_eq!(run("animation.rotRows", &mut c), 1);
        assert_eq!(fake::read(ROWS, 48), want);
        assert_untouched(&c, &entry, 1);
    }
    // declined: the coefficients' cell pointing nowhere
    let mut c = rows(false);
    fake::write_u64(SIN_COEF_CELL, OUTSIDE);
    assert_eq!(run("animation.rotRows", &mut c), 0);
    assert_eq!((c.x[0], fake::read(ROWS, 48)), (ROWS, vec![0xaa; 48]));
    assert_eq!(stats::total_why(Piece::RotRows, Reason::Range), 1);
    // the quaternion way reads no coefficient cell: answered whatever the cells hold
    let mut c = rows(true);
    fake::write_u64(SIN_COEF_CELL, OUTSIDE);
    let want = rows_kernel().expect("the kernel does this call");
    assert_eq!(run("animation.rotRows", &mut c), 1);
    assert_eq!((c.x[0], fake::read(ROWS, 48)), (1, want));
    assert_eq!(stats::total_why(Piece::RotRows, Reason::Range), 1);
}

#[test]
fn the_curves_store_the_plan_in_order() {
    let _g = test_start(Mode::On);
    let mut c = curves_call(1.5);
    fake::write(CACHE + 0x1d, &[0xee; 3]); // (a record's last bytes, never touched)
    // SAFETY: integers and floats: all zero bytes is a valid plan.
    let mut plan = unsafe { Box::<CurvesPlan>::new_zeroed().assume_init() };
    if !ffi::kernels_fma() {
        assert_eq!(curves::real_kernel(ANIM, VALUES, CACHE, 1.5, &raw mut *plan), 0, "no FMA: declined");
        assert_eq!(run("animation.curves", &mut c), 0);
        return;
    }
    assert_eq!(curves::real_kernel(ANIM, VALUES, CACHE, 1.5, &raw mut *plan), 1, "the kernel does this call");
    let (n, rec, val) = (plan.n, plan.rec[0], plan.val[0]);
    assert_eq!((n, val), (1, 1.5));
    let entry = snap(&c);
    assert_eq!(run("animation.curves", &mut c), 1);
    assert_eq!(fake::read(CACHE, 32), rec.to_vec());
    assert_eq!(fake::read(CACHE + 0x1d, 3), vec![0xee; 3]);
    assert_eq!(fake::read(VALUES + 8, 4), 1.5f32.to_le_bytes().to_vec());
    assert_eq!((fake::read(VALUES, 8), fake::read(VALUES + 12, 4)), (vec![0x55; 8], vec![0x55; 4]));
    assert_eq!(fake::marks(), vec![(CACHE, 0x1d), (VALUES + 8, 4)], "the record's written bytes, then the value");
    assert_untouched(&c, &entry, ANIM);
    // declined: a vector curve (the kernel leaves it to the game); nothing written
    let mut c = curves_call(2.5);
    fake::write(CURVES + 0x10, &0x40a0u16.to_le_bytes());
    assert_eq!(run("animation.curves", &mut c), 0);
    assert_eq!(fake::read(CACHE, 32), vec![0; 32]);
    assert_eq!(stats::total_why(Piece::Curves, Reason::Kernel(0)), 1);
}

#[test]
fn the_palette_is_stored_and_x10_set() {
    let _g = test_start(Mode::On);
    if !ffi::kernels_fma() {
        return; // (without_fma_these_kernels_decline_every_call)
    }
    let mut c = palette_call();
    let want = palette_kernel().expect("the kernel does this call");
    assert_eq!(want.len(), 96);
    let entry = snap(&c);
    assert_eq!(run("animation.palette", &mut c), 1, "the loops done: on at their way out");
    assert_eq!(fake::read(PALETTE, 96), want);
    assert_eq!(fake::marks(), vec![(PALETTE, 96)]);
    let mut x = entry.x;
    x[10] = 0xffff_ffff_ffff_fffe; // (w20, sign-extended)
    assert_eq!((c.x, c.vreg, c.fpsr, c.n, c.z), (x, entry.vreg, entry.fpsr, entry.n, entry.z));
    // declined: a palette over its own bone indices
    let mut c = palette_call();
    c.x[0] = INDICES;
    let ind = fake::read(INDICES, 4);
    assert_eq!(run("animation.palette", &mut c), 0);
    assert_eq!((fake::read(INDICES, 4), c.x[10]), (ind, 0));
    assert_eq!(stats::total_why(Piece::Palette, Reason::Kernel(0)), 1);
}

#[test]
fn bone_weight_span_includes_the_last_record_and_clears_on_an_empty_call() {
    let _g = test_start(Mode::On);
    let mut c = bones_call();
    const LAST: usize = 52; // The last weight is over a page beyond the first.
    let active = fake::read(INPUTS, crate::layout::IN_RECORD);
    fake::write(INPUTS, &[0; crate::layout::IN_RECORD]);
    fake::write(INPUTS + (LAST * crate::layout::IN_RECORD) as u64, &active);
    fake::write(HEADER + crate::layout::BONES_COUNT, &((LAST + 1) as u16).to_le_bytes());
    let want = bones_kernel().expect("only the last record is active");
    assert_eq!(run("animation.bones", &mut c), 1);
    let last = OUTPUTS + (LAST * ffi::BONES_RECORD) as u64;
    assert_eq!(fake::marks(), vec![(last, 4), (last + 0x10, 0x50)]);
    assert_eq!(fake::read(OUTPUTS, want.len()), want);

    fake::write(HEADER + crate::layout::BONES_COUNT, &0u16.to_le_bytes());
    fake::write_u64(HEADER, u64::MAX);
    assert_eq!(run("animation.bones", &mut c), 1);
    assert_eq!(fake::marks().len(), 2);
}

#[test]
fn the_world_matrices_and_the_bone_matrices_are_stored() {
    let _g = test_start(Mode::On);
    let mut c = world_call();
    let want = world_kernel(0).expect("the kernel does this call");
    let entry = snap(&c);
    assert_eq!(run("animation.world", &mut c), 1);
    assert_eq!(fake::read(WORLD + 64, 64), want);
    assert_untouched(&c, &entry, POSE);
    let mut c = bones_call();
    let want = bones_kernel().expect("the kernel does this call");
    assert_eq!(want.len(), 192);
    assert_eq!(want[96..], [0x33; 96], "a skipped record keeps its bytes");
    let entry = snap(&c);
    assert_eq!(run("animation.bones", &mut c), 1);
    assert_eq!(fake::read(OUTPUTS, 192), want);
    assert_untouched(&c, &entry, HEADER);
    assert_eq!(
        fake::marks(),
        vec![(WORLD + 64, 64), (OUTPUTS, 4), (OUTPUTS + 0x10, 0x50)],
        "record 0's header word and body; nothing of record 1, skipped, nor of the 12 bytes the routine never writes"
    );
    // every record skipped: the routine stores nothing, and the hook neither
    let mut c = bones_call();
    fake::write(INPUTS + 0x44, &f32s(&[0.0]));
    fake::write(OUTPUTS, &[0x44; 192]);
    let before = fake::marks().len();
    assert_eq!(run("animation.bones", &mut c), 1);
    assert_eq!((fake::read(OUTPUTS, 192), fake::marks().len()), (vec![0x44; 192], before));
    // declined, each by its kernel's reason: a world call of 300 bones, a bone header past the window
    let mut c = world_call();
    c.x[2] = 301;
    assert_eq!(run("animation.world", &mut c), 0);
    assert_eq!(stats::total_why(Piece::World, Reason::Kernel(4)), 1, "size");
    let mut c = bones_call();
    c.x[0] = OUTSIDE - 4;
    assert_eq!(run("animation.bones", &mut c), 0);
    assert_eq!(stats::total_why(Piece::Bones, Reason::Kernel(1)), 1, "range");
}

#[test]
fn a_bone_record_stopped_at_its_zero_test_keeps_its_rows_unwritten() {
    let _g = test_start(Mode::On);
    let mut c = bones_call();
    // record 0's second row all zeros: the two-row way stops after its moves (bones SPEC.md 3.3)
    fake::write(INPUTS + 0x30, &[0; 16]);
    let want = bones_kernel().expect("the kernel does this call");
    assert_eq!(want[0x20..0x50], [0x33; 0x30], "the rows keep their old bytes");
    assert_eq!(run("animation.bones", &mut c), 1);
    assert_eq!(fake::read(OUTPUTS, 192), want);
    assert_eq!(
        fake::marks(),
        vec![(OUTPUTS, 4), (OUTPUTS + 0x10, 0x10), (OUTPUTS + 0x50, 0x10)],
        "the header word, the scale and the translation; not the rows the routine leaves"
    );
}

#[test]
fn bone_header_words_are_copied_in_spans_with_no_unread_page_between() {
    let spans = |out: u64, headers: &[usize]| {
        let mut v = Vec::new();
        assert!(bones::header_spans(out, headers.iter().copied(), |a, b| {
            v.push((a, b));
            true
        }));
        v
    };
    let page = HEAP;
    assert_eq!(spans(page, &[]), vec![]);
    assert_eq!(spans(page, &[0, 1, 2]), vec![(0, 196)]);
    // record 43's header word on the next page: no page between, one span
    assert_eq!(spans(page, &[0, 43]), vec![(0, 43 * 96 + 4)]);
    // record 100's two pages on: the page between holds no header word read, two spans
    assert_eq!(spans(page, &[0, 1, 100, 101]), vec![(0, 100), (9600, 9700)]);
    // a record 0 on a page's last word: record 1 starts the next page, one span
    assert_eq!(spans(page + 0xffc, &[0, 1, 44]), vec![(0, 44 * 96 + 4)]);
    // a read that fails stops the rest
    let mut n = 0;
    assert!(!bones::header_spans(page, [0, 100, 200].into_iter(), |_, _| {
        n += 1;
        false
    }));
    assert_eq!(n, 1);
}

#[test]
fn an_output_inside_the_games_image_is_declined_before_any_store() {
    let _g = test_start(Mode::On);
    if !ffi::kernels_fma() {
        return; // (without_fma_these_kernels_decline_every_call)
    }
    let image = host_sys::info::MainImage { base: HEAP + 0x200, size: 0x100, code_end: HEAP + 0x280 };
    for check in [false, true] {
        crate::MODE.store(if check { Mode::Check } else { Mode::On } as u8, Relaxed);
        let mut c = blend(false);
        fake::set_main_image(image);
        let rec = fake::read(RECORD, 0x48);
        assert_eq!(run("animation.blend", &mut c), 0);
        assert_eq!(fake::read(RECORD, 0x48), rec);
        let mut c = rows(true);
        fake::set_main_image(host_sys::info::MainImage { base: ROWS + 0x20, size: 0x10, code_end: ROWS + 0x20 });
        assert_eq!(run("animation.rotRows", &mut c), 0);
        assert_eq!((c.x[0], fake::read(ROWS, 48)), (ROWS, vec![0xaa; 48]));
        let mut c = world_call();
        fake::set_main_image(host_sys::info::MainImage { base: WORLD + 100, size: 4, code_end: WORLD + 100 });
        assert_eq!(run("animation.world", &mut c), 0);
        fake::set_main_image(host_sys::info::MainImage { base: 0, size: 0, code_end: 0 });
    }
    // a record in the loaded image but outside the main module (the image's other modules): declined too
    crate::MODE.store(Mode::On as u8, Relaxed);
    let mut c = blend(false);
    let page = SINCOS_CELL & !0xfff;
    fake::set_image_span(page, page + 0x1000);
    (c.x[1], c.x[3]) = (page + 0x100, 0);
    let before = fake::read(page + 0x100, 0x48);
    assert_eq!(run("animation.blend", &mut c), 0);
    assert_eq!(fake::read(page + 0x100, 0x48), before);
    assert!(fake::marks().is_empty());
    assert_eq!(stats::total_why(Piece::Blend, Reason::Output), 3);
    assert_eq!(stats::total_why(Piece::RotRows, Reason::Output), 2);
    assert_eq!(stats::total_why(Piece::World, Reason::Kernel(2)), 2, "the world kernel's store resolver");
}

#[test]
fn hos_ab_runs_the_switchs_off_side_lifted() {
    let _g = test_start(Mode::On);
    if !ffi::kernels_fma() {
        return; // (without_fma_these_kernels_decline_every_call)
    }
    fake::set_ab("HOS_NATIVE_ANIMATION", Some(0));
    let mut c = blend(false);
    let rec = fake::read(RECORD, 0x48);
    assert_eq!(run("animation.blend", &mut c), 0);
    let mut c = palette_call();
    assert_eq!(run("animation.palette", &mut c), 0);
    assert_eq!((fake::read(RECORD, 0x48), fake::read(PALETTE, 96)), (rec, vec![0xcc; 96]), "nothing written");
    fake::set_ab("HOS_NATIVE_ANIMATION", None);
    let mut c = blend(false);
    assert_eq!(run("animation.blend", &mut c), 1);
    assert_eq!((stats::total_why(Piece::Blend, Reason::Ab), stats::total_why(Piece::Palette, Reason::Ab)), (1, 1));
}

/// A lifted stand-in for a whole routine: writes `bytes` at `at` and returns `x0`.
fn lifted(f: u64, at: u64, bytes: Vec<u8>, x0: u64) {
    fake::add_function(f, move |_| {
        fake::write(at, &bytes);
        host_sys::call::CallResult { x0, s0: 0.0, s1: 0.0 }
    });
}

/// A blend kernel with a planted fault: the real one, then one byte of the record off.
fn broken_euler(res: *const u8, rec: *mut u8, sincos: *const u8, w: f32) -> c_int {
    // SAFETY: as the real kernel's: the hook resolved each range.
    let done = unsafe { ffi::anim_blend_euler(res, rec, sincos, w) };
    // SAFETY: the record's 0x48 bytes.
    unsafe { *rec.add(0x24) ^= 1 };
    done
}

#[test]
fn check_mode_compares_every_write_and_catches_a_planted_fault() {
    let _g = test_start(Mode::Check);
    if !ffi::kernels_fma() {
        return; // (without_fma_these_kernels_decline_every_call)
    }
    let mut c = blend(false);
    let entry_rec = fake::read(RECORD, 0x48);
    let want = blend_kernel(false).expect("the kernel does this call");
    lifted(BLEND_FN, RECORD, want.clone(), BLENDER);
    assert_eq!(run("animation.blend", &mut c), 1, "check mode: the hook ran the lifted routine");
    assert_eq!((stats::total(Piece::Blend, S::Checked), stats::total(Piece::Blend, S::Mismatch)), (1, 0));
    // the planted fault: the kernel's answer one bit off from the lifted routine's
    fake::write(RECORD, &entry_rec);
    rotations::KERNELS.set(rotations::Kernels { euler: broken_euler, ..rotations::Kernels::REAL });
    let mut c = blend(false);
    assert_eq!(run("animation.blend", &mut c), 1);
    assert_eq!((stats::total(Piece::Blend, S::Checked), stats::total(Piece::Blend, S::Mismatch)), (2, 1));
    let lines = fake::log_lines();
    assert!(
        lines.iter().any(|(_, l)| l.contains("MISMATCH (the first) in blend f_814f6c60: the blended record byte 36")),
        "{lines:?}"
    );
    // a lifted routine that leaves x0 otherwise (the blend keeps the caller's): a mismatch
    rotations::KERNELS.set(rotations::Kernels::REAL);
    fake::write(RECORD, &entry_rec);
    lifted(BLEND_FN, RECORD, want, 0);
    let mut c = blend(false);
    assert_eq!(run("animation.blend", &mut c), 1);
    assert_eq!(stats::total(Piece::Blend, S::Mismatch), 2);
    // the rows: x0 must be 1 after the lifted routine too
    let mut c = rows(true);
    let rows_want = rows_kernel().expect("the kernel does this call");
    lifted(ROT_ROWS_FN, ROWS, rows_want.clone(), 1);
    assert_eq!(run("animation.rotRows", &mut c), 1);
    fake::write(ROWS, &[0xaa; 48]);
    lifted(ROT_ROWS_FN, ROWS, rows_want, 0);
    let mut c = rows(true);
    assert_eq!(run("animation.rotRows", &mut c), 1);
    assert_eq!((stats::total(Piece::RotRows, S::Checked), stats::total(Piece::RotRows, S::Mismatch)), (2, 1));
    // a declined call is not compared: the lifted routine runs on its own
    let mut c = blend(false);
    c.fpcr = 1 << 22;
    assert_eq!(run("animation.blend", &mut c), 0);
    // no lifted routine to run from the hook: not compared
    let mut c = blend_quat_without_lifted();
    assert_eq!(run("animation.blendQuat", &mut c), 0);
    assert_eq!(stats::total(Piece::BlendQuat, S::Unchecked), 1);
}

fn blend_quat_without_lifted() -> Ctx {
    let c = blend(true);
    assert!(!host_sys::call::has(BLEND_QUAT_FN));
    c
}

/// A world kernel with a planted fault: the real one, then its write dropped (it says it writes nothing).
fn world_dropping(call: &WorldCall, o: *mut WorldOut, why: &mut c_int) -> c_int {
    let done = world::real_kernel(call, o, why);
    // SAFETY: the answer the kernel just filled.
    unsafe { (*o).written = 0 };
    done
}

/// A bone kernel with a planted fault: the real one, then a byte of record 0's first row off.
fn bones_extra(call: &BonesCall, res: &mut BonesResult, why: &mut c_int) -> c_int {
    let done = bones::real_kernel(call, res, why);
    // SAFETY: the kernel's scratch, of `room` bytes.
    unsafe { *call.scratch.add(0x24) ^= 0x80 };
    done
}

#[test]
fn check_mode_catches_a_write_the_kernel_leaves_out_or_adds() {
    let _g = test_start(Mode::Check);
    let mut c = world_call();
    let want = world_kernel(0).expect("the kernel does this call");
    lifted(WORLD_FN, WORLD + 64, want.clone(), POSE);
    assert_eq!(run("animation.world", &mut c), 1);
    assert_eq!(stats::total(Piece::World, S::Mismatch), 0);
    // the destinations come from the routine's arguments, not from the kernel's answer: a dropped write shows
    fake::write(WORLD + 64, &[0x77; 64]);
    world::KERNEL.set(world_dropping);
    let mut c = world_call();
    assert_eq!(run("animation.world", &mut c), 1);
    assert_eq!(stats::total(Piece::World, S::Mismatch), 1);
    assert!(
        fake::log_lines().iter().any(|(_, l)| l.contains("in world f_81501180: the world matrices, bone 0 byte 0"))
    );
    // a byte the routine writes, otherwise in the kernel's answer
    let mut c = bones_call();
    let want = bones_kernel().expect("the kernel does this call");
    lifted(BONES_FN, OUTPUTS, want, 0x1234);
    bones::KERNEL.set(bones_extra);
    assert_eq!(run("animation.bones", &mut c), 1, "(x0 dead: not compared)");
    assert_eq!((stats::total(Piece::Bones, S::Checked), stats::total(Piece::Bones, S::Mismatch)), (1, 1));
    // the curves: a record the lifted routine writes and the kernel's answer does not
    if !ffi::kernels_fma() {
        return;
    }
    let mut c = curves_call(1.5);
    let mut rec = [0u8; 32];
    rec[0] = 1;
    lifted(CURVES_FN, CACHE, rec.to_vec(), 0);
    assert_eq!(run("animation.curves", &mut c), 1);
    assert_eq!((stats::total(Piece::Curves, S::Checked), stats::total(Piece::Curves, S::Mismatch)), (1, 1));
    // a curves kernel with a planted fault (its value one bit off) against a lifted stand-in with the true answer
    let mut c = curves_call(1.5);
    // SAFETY: integers and floats: all zero bytes is a valid plan.
    let mut plan = unsafe { Box::<CurvesPlan>::new_zeroed().assume_init() };
    assert_eq!(curves::real_kernel(ANIM, VALUES, CACHE, 1.5, &raw mut *plan), 1);
    let (rec, val) = (plan.rec[0], plan.val[0]);
    fake::add_function(CURVES_FN, move |_| {
        fake::write(CACHE, &rec[..0x1d]);
        fake::write(VALUES + 8, &val.to_le_bytes());
        host_sys::call::CallResult { x0: 0, s0: 0.0, s1: 0.0 }
    });
    assert_eq!(run("animation.curves", &mut c), 1);
    assert_eq!(stats::total(Piece::Curves, S::Mismatch), 1, "the true kernel against the true answer");
    curves::KERNEL.set(broken_curves);
    let mut c = curves_call(1.5);
    assert_eq!(run("animation.curves", &mut c), 1);
    assert_eq!((stats::total(Piece::Curves, S::Checked), stats::total(Piece::Curves, S::Mismatch)), (3, 2));
}

/// A curves kernel with a planted fault: the real one, then curve 0's value one bit off.
fn broken_curves(anim: u64, result: u64, cache: u64, frame: f32, plan: *mut CurvesPlan) -> c_int {
    let done = curves::real_kernel(anim, result, cache, frame, plan);
    // SAFETY: the plan the kernel just filled.
    unsafe { (*plan).val[0] = f32::from_bits((*plan).val[0].to_bits() ^ 1) };
    done
}

/// A palette kernel with a planted fault: the real one, then one byte of the rigid matrix off.
fn broken_palette(obj: u64, out: u64, scratch: *mut u8, room: usize, bytes: &mut u32) -> c_int {
    let done = palette::real_kernel(obj, out, scratch, room, bytes);
    // SAFETY: the kernel's scratch, of `room` bytes.
    unsafe { *scratch.add(48 + 5) ^= 2 };
    done
}

#[test]
fn check_mode_compares_the_palette_and_x10_at_the_way_out() {
    let _g = test_start(Mode::Check);
    if !ffi::kernels_fma() {
        return; // (without_fma_these_kernels_decline_every_call)
    }
    let mut c = palette_call();
    let want = palette_kernel().expect("the kernel does this call");
    // the lifted loops: the palette written, x10 set (here by the test, at the way out's context)
    assert_eq!(run("animation.palette", &mut c), 0, "check mode: the lifted loops run");
    fake::write(PALETTE, &want);
    c.x[10] = 0xffff_ffff_ffff_fffe;
    assert_eq!(run("animation.paletteEnd", &mut c), 0);
    let s = |x| stats::total(Piece::Palette, x);
    assert_eq!((s(S::Checked), s(S::Mismatch)), (1, 0));
    // x10 otherwise, x19 changed through the loops, the palette's byte off (a planted fault): each a mismatch
    for r in [10, 19, 21, 28, 29, 31, 32 + 8, 32 + 15] {
        let mut c = palette_call();
        assert_eq!(run("animation.palette", &mut c), 0);
        fake::write(PALETTE, &want);
        c.x[10] = 0xffff_ffff_ffff_fffe;
        if r < 32 {
            c.x[r] ^= 8;
        } else {
            c.vreg[r - 32][0] ^= 8; // (a low half of v8-v15)
        }
        run("animation.paletteEnd", &mut c);
    }
    // the upper half of a callee-saved vector register, and a scratch register, are not compared
    let mut c = palette_call();
    assert_eq!(run("animation.palette", &mut c), 0);
    fake::write(PALETTE, &want);
    c.x[10] = 0xffff_ffff_ffff_fffe;
    (c.vreg[9][1], c.x[11]) = (c.vreg[9][1] ^ 1, 0x1111);
    run("animation.paletteEnd", &mut c);
    assert_eq!(s(S::Mismatch), 8);
    palette::KERNEL.set(broken_palette);
    let mut c = palette_call();
    assert_eq!(run("animation.palette", &mut c), 0);
    fake::write(PALETTE, &want);
    c.x[10] = 0xffff_ffff_ffff_fffe;
    run("animation.paletteEnd", &mut c);
    assert_eq!(s(S::Mismatch), 9);
    assert!(fake::log_lines().iter().any(|(_, l)| l.contains("in palette f_81500200: x10 host")));
    // two entries without a way out between: the first not compared; a third left waiting at the close
    palette::KERNEL.set(palette::real_kernel);
    let mut c = palette_call();
    run("animation.palette", &mut c);
    let mut c = palette_call();
    run("animation.palette", &mut c);
    fake::write(PALETTE, &want);
    c.x[10] = 0xffff_ffff_ffff_fffe;
    run("animation.paletteEnd", &mut c);
    let mut c = palette_call();
    run("animation.palette", &mut c);
    assert_eq!((s(S::Native), s(S::Checked), s(S::Unchecked), s(S::Pending)), (14, 12, 1, 1));
    crate::end();
    let lines: Vec<String> = fake::log_lines().into_iter().map(|(_, l)| l).collect();
    assert!(
        lines
            .iter()
            .any(|l| l.contains("palette f_81500200: calls 14, native 14, lifted 0, compared 12, not compared 2")),
        "answered = compared + not compared at the close: {lines:?}"
    );
}

#[test]
fn check_mode_compares_fpcr_at_the_palettes_way_out() {
    let _g = test_start(Mode::Check);
    if !ffi::kernels_fma() {
        return; // (without_fma_these_kernels_decline_every_call)
    }
    let mut c = palette_call();
    let want = palette_kernel().expect("the kernel does this call");
    assert_eq!(run("animation.palette", &mut c), 0);
    fake::write(PALETTE, &want);
    c.x[10] = 0xffff_ffff_ffff_fffe;
    c.fpcr = 1 << 24;
    run("animation.paletteEnd", &mut c);
    assert_eq!(stats::total(Piece::Palette, S::Mismatch), 1);
    assert!(fake::log_lines().iter().any(|(_, l)| l.contains("in palette f_81500200: FPCR host 0x0 lifted 0x1000000")));
}

#[test]
fn a_build_without_the_way_out_compares_nothing_there() {
    let _g = test_start(Mode::Check);
    if !ffi::kernels_fma() {
        return; // (without_fma_these_kernels_decline_every_call)
    }
    // (a build of these addresses whose lift placed no way out: as the start found it)
    crate::END_MISSING.store(1, Relaxed);
    let mut c = palette_call();
    assert_eq!(run("animation.palette", &mut c), 0);
    let s = |x| stats::total(Piece::Palette, x);
    assert_eq!((s(S::Native), s(S::Unchecked), s(S::Pending)), (1, 1, 0));
    assert!(palette::PENDING.with_borrow(Option::is_none));
}

#[test]
fn under_flush_to_zero_and_any_status_the_hooks_leave_fpsr_as_it_was() {
    let _g = test_start(Mode::On);
    for fpsr in [0, u64::from(crate::FPSR_IN), 0x10] {
        let mut c = world_call();
        (c.fpcr, c.fpsr) = (1 << 24, fpsr);
        let want = world_kernel(1).expect("the kernel does this call under FZ");
        assert_eq!(run("animation.world", &mut c), 1);
        assert_eq!((fake::read(WORLD + 64, 64), c.fpsr), (want, fpsr));
        let mut c = blend(true);
        (c.fpcr, c.fpsr) = (1 << 24, fpsr);
        assert_eq!(run("animation.blendQuat", &mut c), i32::from(ffi::kernels_fma()));
        assert_eq!(c.fpsr, fpsr);
    }
}

#[test]
fn the_close_logs_the_counts_and_a_declines_line_a_piece() {
    let _g = test_start(Mode::On);
    if !ffi::kernels_fma() {
        return; // (without_fma_these_kernels_decline_every_call)
    }
    let mut c = blend(false);
    assert_eq!(run("animation.blend", &mut c), 1);
    c.fpcr = 1 << 23;
    assert_eq!(run("animation.blend", &mut c), 0);
    c.fpcr = 0;
    fake::write(BLENDER + 0xc, &[1]);
    assert_eq!(run("animation.blend", &mut c), 0);
    let mut c = world_call();
    c.x[2] = 400;
    assert_eq!(run("animation.world", &mut c), 0);
    crate::end();
    let lines: Vec<String> = fake::log_lines().into_iter().map(|(_, l)| l).collect();
    let all = lines.join("\n");
    assert!(
        all.contains(
            "animation (HOS_NATIVE_ANIMATION=1) blend f_814f6c60: calls 3, native 1, lifted 2; blend quat f_814f7080: calls 0"
        ),
        "{all}"
    );
    assert!(
        lines
            .iter()
            .any(|l| l.starts_with("animation declines blend f_814f6c60: calls 3 (declined 2), records 3, lifted 2")
                && l.contains("gate: FPCR call: calls 1")
                && l.contains("path: the blender's multiplicative scale mode call: calls 1")),
        "{all}"
    );
    assert!(
        lines.iter().any(|l| l.starts_with("animation declines world f_81501180: calls 1 (declined 1)")
            && l.contains("more than 256 bones (kernel): calls 1")),
        "{all}"
    );
    assert!(lines.iter().any(|l| l.starts_with("animation declines bones f_814f9460: calls 0")), "{all}");
    assert!(lines.iter().all(|l| l.len() < 1023));
}

#[test]
fn a_workers_last_calls_reach_the_close() {
    let _g = test_start(Mode::On);
    if !ffi::kernels_fma() {
        return; // (without_fma_these_kernels_decline_every_call)
    }
    std::thread::spawn(|| {
        host_sys::fake::set_build("test", crate::layout::BUILD);
        for _ in 0..3 {
            let mut c = blend(false);
            run("animation.blend", &mut c);
        }
    })
    .join()
    .expect("the worker");
    assert_eq!((stats::total(Piece::Blend, S::Calls), stats::total(Piece::Blend, S::Native)), (3, 3));
    crate::end();
    assert!(fake::log_lines().iter().any(|(_, l)| l.contains("blend f_814f6c60: calls 3, native 3, lifted 0")));
}

#[test]
fn without_fma_these_kernels_decline_every_call() {
    let _g = test_start(Mode::On);
    if ffi::kernels_fma() {
        return; // (a build with FMA: the other tests hold its answers)
    }
    let (mut b, mut q, mut r, mut v, mut p) = (blend(false), blend(true), rows(true), curves_call(1.5), palette_call());
    assert_eq!(run("animation.blend", &mut b), 0);
    assert_eq!(run("animation.blendQuat", &mut q), 0);
    assert_eq!(run("animation.rotRows", &mut r), 0);
    assert_eq!(run("animation.curves", &mut v), 0);
    assert_eq!(run("animation.palette", &mut p), 0);
    for k in [Piece::Blend, Piece::BlendQuat, Piece::RotRows, Piece::Curves, Piece::Palette] {
        assert_eq!(stats::total_why(k, Reason::Kernel(0)), 1, "{k:?}");
    }
    assert!(fake::marks().is_empty());
    // the world and bone kernels answer without FMA
    let mut c = world_call();
    assert_eq!(run("animation.world", &mut c), 1);
    let mut c = bones_call();
    assert_eq!(run("animation.bones", &mut c), 1);
}

#[test]
fn an_input_or_output_in_the_routines_own_stack_frame_is_declined() {
    let _g = test_start(Mode::On);
    // the bone header just below the stack pointer, where the routine saves its registers before it reads the header
    let mut c = bones_call();
    let hdr = fake::read(HEADER, 16);
    fake::write(SP - 0x20, &hdr);
    c.x[0] = SP - 0x20;
    let out = fake::read(OUTPUTS, 192);
    assert_eq!(run("animation.bones", &mut c), 0);
    assert_eq!(fake::read(OUTPUTS, 192), out);
    assert_eq!(stats::total_why(Piece::Bones, Reason::Kernel(1)), 1, "range: the frame is refused");
    // the world matrices' block in the 4 KiB below the stack pointer of a routine with no frame: answered
    let mut c = world_call();
    c.x[31] = WORLD + 0x100;
    assert_eq!(run("animation.world", &mut c), 1, "a leaf with no frame");
    if !ffi::kernels_fma() {
        return;
    }
    // a blend's result in its frame
    let mut c = blend(false);
    let res = fake::read(RESULT, 0x30);
    fake::write(SP - 0x30, &res);
    c.x[2] = SP - 0x30;
    let rec = fake::read(RECORD, 0x48);
    assert_eq!(run("animation.blend", &mut c), 0);
    assert_eq!(fake::read(RECORD, 0x48), rec);
    assert_eq!(stats::total_why(Piece::Blend, Reason::Range), 1);
}

#[test]
fn a_blends_result_over_its_sine_table_is_declined() {
    let _g = test_start(Mode::On);
    if !ffi::kernels_fma() {
        return;
    }
    let mut c = blend(false);
    let res = fake::read(RESULT, 0x30);
    fake::write(SINCOS + 0x100, &res);
    c.x[2] = SINCOS + 0x100;
    let rec = fake::read(RECORD, 0x48);
    assert_eq!(run("animation.blend", &mut c), 0);
    assert_eq!(fake::read(RECORD, 0x48), rec);
    assert_eq!(stats::total_why(Piece::Blend, Reason::Overlap), 1);
}

#[test]
fn another_game_build_installs_no_hook() {
    let _g = test_start(Mode::On);
    fake::set_build("test", "0123456789abcdef0123456789abcdef01234567");
    assert!(crate::callbacks().is_empty(), "the addresses are e0f3ccfa's");
    fake::set_build("test", crate::layout::BUILD);
    assert_eq!(crate::callbacks().len(), 1);
}

#[test]
fn under_flush_to_zero_the_worlds_boundary_class_is_declined() {
    let _g = test_start(Mode::On);
    // bone 1 copies its parent's matrix (no rotation, no translation) and scales it by (1 - 2^-24): the parent's
    // column of 2^-126 times that lies just below the smallest normal and rounds up to it; the Arm flushes it under
    // FZ, the lift does not (world SPEC.md 0.5)
    let set = || {
        world_call();
        fake::write_u32(LOCAL + 0x60, 0x0c00_0000);
        fake::write(LOCAL + 0x60 + 0x10, &f32s(&[f32::from_bits(0x3f7f_ffff), 1.0, 1.0, 0.0]));
        fake::write(WORLD, &f32s(&[f32::from_bits(0x0080_0000), 0.0, 0.0, 0.0]));
    };
    set();
    let mut c = world_call_regs();
    c.fpcr = 1 << 24;
    let before = fake::read(WORLD + 64, 64);
    assert_eq!(run("animation.world", &mut c), 0, "FZ: the boundary class declined");
    assert_eq!(fake::read(WORLD + 64, 64), before);
    assert_eq!(stats::total_why(Piece::World, Reason::Kernel(7)), 1, "narrow");
    // without FZ both give 2^-126: answered
    set();
    let mut c = world_call_regs();
    let want = world_kernel(0).expect("the kernel does this call without FZ");
    assert_eq!(run("animation.world", &mut c), 1);
    assert_eq!(fake::read(WORLD + 64, 4), want[..4].to_vec());
    assert_eq!(want[..4], 0x0080_0000u32.to_le_bytes(), "2^-126");
}

#[test]
fn a_world_call_that_computes_a_nan_is_declined_and_a_copied_nan_answered() {
    let _g = test_start(Mode::On);
    let inf = f32::INFINITY;
    // bone 1's quarter turn meets an infinite lane of its parent: its first product is inf x 0, a NaN the routine makes
    // (main's lift gives x86's NaN bits there): declined `nan`, nothing written
    world_call();
    fake::write(WORLD, &f32s(&[inf, 0.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.5, 0.25, 0.0, 1.0]));
    let mut c = world_call_regs();
    let before = fake::read(WORLD + 64, 64);
    assert_eq!(run("animation.world", &mut c), 0, "a computed NaN: declined");
    assert_eq!(fake::read(WORLD + 64, 64), before, "nothing written");
    assert_eq!(stats::total_why(Piece::World, Reason::Kernel(8)), 1, "nan");
    // a NaN lane of the parent through the products (a NaN operand): the result is still an operation's NaN
    world_call();
    fake::write_u32(WORLD + 4, 0x7fc0_1234);
    let mut c = world_call_regs();
    assert_eq!(run("animation.world", &mut c), 0, "a NaN operand's NaN: declined");
    assert_eq!(fake::read(WORLD + 64, 64), before, "nothing written");
    assert_eq!(stats::total_why(Piece::World, Reason::Kernel(8)), 2, "nan");
    // the bone copies its parent (no rotation, no translation, unit scale): the parent's NaNs, a signalling one
    // included, are copied as their bits, no operation makes them: answered as before
    world_call();
    fake::write_u32(LOCAL + 0x60, 0x0f00_0000);
    let mut parent = f32s(&[inf, 0.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.5, 0.25, 0.0, 1.0]);
    parent[4..8].copy_from_slice(&0x7f80_0001u32.to_le_bytes());
    parent[52..56].copy_from_slice(&0xffc0_0000u32.to_le_bytes());
    fake::write(WORLD, &parent);
    let mut c = world_call_regs();
    let want = world_kernel(0).expect("a copied NaN: answered");
    assert_eq!(want, parent);
    assert_eq!(run("animation.world", &mut c), 1);
    assert_eq!(fake::read(WORLD + 64, 64), parent);
    // an ordinary call: answered as before
    world_call();
    let mut c = world_call_regs();
    let want = world_kernel(0).expect("an ordinary call: answered");
    assert_eq!(run("animation.world", &mut c), 1);
    assert_eq!(fake::read(WORLD + 64, 64), want);
    assert_eq!(stats::total_why(Piece::World, Reason::Kernel(8)), 2, "no more nan declines");
}

/// The world call's registers alone (its memory as the test left it).
fn world_call_regs() -> Ctx {
    let mut c = Ctx::zeroed();
    c.x[31] = SP;
    (c.x[0], c.x[1], c.x[2]) = (POSE, 1, 2);
    c
}

/// A hooked piece's call (the bone matrices, wired, and the rotation rows, the curves, the palette and the world
/// matrices: unwired, their hooks kept for these tests, run as [`run`] runs them): its site, the call's set-up, its
/// code, the bytes it may write, and whether its kernel needs FMA to answer.
struct Hooked {
    site: &'static str,
    call: fn() -> Ctx,
    code: &'static native_hook::Stock,
    piece: Piece,
    out: (u64, usize),
    fma: bool,
}

static HOOKED: [Hooked; 5] = [
    Hooked {
        site: "animation.rotRows",
        call: || rows(true),
        code: &ROT_ROWS_CODE,
        piece: Piece::RotRows,
        out: (ROWS, 48),
        fma: true,
    },
    Hooked {
        site: "animation.curves",
        call: || curves_call(1.5),
        code: &CURVES_CODE,
        piece: Piece::Curves,
        out: (CACHE, 32),
        fma: true,
    },
    Hooked {
        site: "animation.palette",
        call: palette_call,
        code: &PALETTE_CODE,
        piece: Piece::Palette,
        out: (PALETTE, 96),
        fma: true,
    },
    Hooked {
        site: "animation.world",
        call: world_call,
        code: &WORLD_CODE,
        piece: Piece::World,
        out: (WORLD + 64, 64),
        fma: false,
    },
    Hooked {
        site: "animation.bones",
        call: bones_call,
        code: &BONES_CODE,
        piece: Piece::Bones,
        out: (OUTPUTS, 192),
        fma: false,
    },
];

#[test]
fn patched_or_unknown_code_runs_each_hooked_piece_translated() {
    let _g = test_start(Mode::On);
    let l = &crate::layout::CURVE_LIB;
    let lib = [l.search_f32, l.search_s16, l.search_u8, l.cubic_f32, l.cubic_u16, l.cubic_u8, l.linear_f32];
    let lib = lib.into_iter().chain([l.linear_u16, l.linear_u8, l.step_f32, l.step_u16, l.step_u8]);
    let spans: Vec<u64> = CURVES_CODE.spans()[1..].iter().map(|s| s.0).collect();
    assert_eq!(spans, lib.collect::<Vec<_>>(), "the curves' code: the routine, then the twelve the kernel evaluates");
    let fma = ffi::kernels_fma();
    for w in &HOOKED {
        let &(at, len) = w.code.spans().last().expect("a span");
        let end = at + len;
        // (the build's patch ranges, whether the piece answers, what the case is): a patch of each span's last byte
        // (the routine's, a caller's or thunk's, a callee's the kernel stands in for)
        let mut cases: Vec<_> = w
            .code
            .spans()
            .iter()
            .map(|&(a, n)| (Some(vec![(a + n - 1, a + n)]), false, "a patch of a span's last byte"))
            .collect();
        cases.extend([
            (None, false, "a build that says nothing of its patches"),
            (Some(vec![(end, end + 1)]), true, "a patch of the byte after the last span"),
            (Some(Vec::new()), true, "no patch"),
        ]);
        for (ranges, stock, what) in cases {
            host_sys::info::set_exefs_writes(ranges);
            w.code.forget();
            let mut c = (w.call)();
            let (before, marks, entry) = (fake::read(w.out.0, w.out.1), fake::marks().len(), snap(&c));
            let answered = run(w.site, &mut c);
            if stock {
                assert_eq!(answered, i32::from(fma || !w.fma), "{}: {what}", w.site);
            } else {
                assert_eq!(answered, 0, "{}: {what}", w.site);
                assert_eq!((fake::read(w.out.0, w.out.1), fake::marks().len()), (before, marks), "{}: {what}", w.site);
                assert_untouched(&c, &entry, entry.x[0]);
            }
        }
        let spans = w.code.spans().len() as i64;
        assert_eq!(stats::total_why(w.piece, Reason::Patched), spans + 1, "{}", w.site);
    }
    // the callers and callees the kit names, each a span of its piece
    let has = |code: &native_hook::Stock, f: u64| code.spans().iter().any(|s| s.0 == f);
    assert!(has(&WORLD_CODE, 0x8150_0960) && has(&BONES_CODE, 0x802c_8380) && has(&BONES_CODE, 0x83c6_1d40));
    // in check mode too: declined before the kernel, nothing compared
    crate::MODE.store(Mode::Check as u8, Relaxed);
    host_sys::info::set_exefs_writes(None);
    for w in &HOOKED {
        w.code.forget();
        let mut c = (w.call)();
        assert_eq!(run(w.site, &mut c), 0, "{}", w.site);
        let spans = w.code.spans().len() as i64;
        assert_eq!(stats::total_why(w.piece, Reason::Patched), spans + 2, "{}", w.site);
        assert_eq!(stats::total(w.piece, S::Checked), 0, "{}", w.site);
    }
}

thread_local! {
    /// The MXCSR the last planted kernel below was entered at.
    static SEEN: core::cell::Cell<u32> = const { core::cell::Cell::new(0) };
}

fn seen_rows(res: *const u8, out: *mut u8, sc: *const u8, cc: *const u8) -> c_int {
    SEEN.set(native_hook::fp::mxcsr());
    (rotations::Kernels::REAL.rows)(res, out, sc, cc)
}

fn seen_curves(anim: u64, result: u64, cache: u64, frame: f32, plan: *mut CurvesPlan) -> c_int {
    SEEN.set(native_hook::fp::mxcsr());
    curves::real_kernel(anim, result, cache, frame, plan)
}

fn seen_palette(obj: u64, out: u64, scratch: *mut u8, room: usize, bytes: &mut u32) -> c_int {
    SEEN.set(native_hook::fp::mxcsr());
    palette::real_kernel(obj, out, scratch, room, bytes)
}

fn seen_world(call: &WorldCall, o: *mut WorldOut, why: &mut c_int) -> c_int {
    SEEN.set(native_hook::fp::mxcsr());
    world::real_kernel(call, o, why)
}

fn seen_bones(call: &BonesCall, res: &mut BonesResult, why: &mut c_int) -> c_int {
    SEEN.set(native_hook::fp::mxcsr());
    bones::real_kernel(call, res, why)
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
fn on_a_game_threads_float_control_each_kernel_runs_at_its_proofs_and_the_callers_comes_back() {
    use native_hook::fp::{DEFAULT, mxcsr};
    // a game thread under FZ since #2235: FTZ and DAZ, with a flag (precision) raised; and one at the default
    const GAME: u32 = 0x9FC0 | 0x20;
    let _g = test_start(Mode::On);
    rotations::KERNELS.set(rotations::Kernels { rows: seen_rows, ..rotations::Kernels::REAL });
    curves::KERNEL.set(seen_curves);
    palette::KERNEL.set(seen_palette);
    world::KERNEL.set(seen_world);
    bones::KERNEL.set(seen_bones);
    let fma = ffi::kernels_fma();
    for w in &HOOKED {
        let mut got = Vec::new();
        for word in [DEFAULT, GAME] {
            let mut c = (w.call)();
            c.fpcr = 1 << 24; // (FZ, as the game runs)
            SEEN.set(0);
            let at = AtWord::set(word);
            let answered = run(w.site, &mut c);
            let after = mxcsr();
            drop(at);
            assert_eq!(after, word, "{}: the caller's word back", w.site);
            assert_eq!(SEEN.get(), DEFAULT | (word & 0x3f), "{}: the kernel entered at the default", w.site);
            assert_eq!(answered, i32::from(fma || !w.fma), "{}", w.site);
            got.push((answered, fake::read(w.out.0, w.out.1), c.x, c.vreg, c.fpsr, c.n, c.z));
        }
        assert!(got[0] == got[1], "{}: the same answer and bytes at {GAME:#x} as at {DEFAULT:#x}", w.site);
    }
    // check mode: the kernel at the default, the lifted routine at the thread's word, the two equal
    crate::MODE.store(Mode::Check as u8, Relaxed);
    let mut c = world_call();
    c.fpcr = 1 << 24;
    let want = world_kernel(1).expect("the kernel does this call under FZ");
    let lifted_at = std::sync::Arc::new(core::sync::atomic::AtomicU32::new(0));
    let l = lifted_at.clone();
    fake::add_function(WORLD_FN, move |_| {
        l.store(mxcsr(), Relaxed);
        fake::write(WORLD + 64, &want);
        host_sys::call::CallResult { x0: POSE, s0: 0.0, s1: 0.0 }
    });
    SEEN.set(0);
    let at = AtWord::set(GAME);
    assert_eq!(run("animation.world", &mut c), 1);
    let after = mxcsr();
    drop(at);
    assert_eq!((after, SEEN.get(), lifted_at.load(Relaxed)), (GAME, DEFAULT | 0x20, GAME));
    assert_eq!((stats::total(Piece::World, S::Checked), stats::total(Piece::World, S::Mismatch)), (1, 0));
}
