use super::*;
use crate::layout::WINDOW;
use crate::tests::{TEST, setup};
use game_sites::{Handler, SiteId};
use host_sys::{ctx::Ctx, fake};

unsafe extern "C" {
    fn bounds_has_native_rotation() -> i32;
}
fn has_fma_kernel() -> bool {
    // SAFETY: reports a build-time constant and takes no arguments.
    unsafe { bounds_has_native_rotation() != 0 }
}

fn fire(name: &str, ctx: &mut Ctx) -> i32 {
    let (_, callback) = crate::callbacks().into_iter().find(|(site, _)| *site == name).unwrap();
    Handler::Fn(callback).run_for_test(SiteId::by_name(name).unwrap(), ctx)
}

fn sample(base: u64, mode: &str, zero_angle: bool) -> Ctx {
    setup(mode, base);
    fake::map(ROT_EPSILON, 8);
    let epsilon: f64 = if zero_angle { 100.0 } else { 0.0 };
    fake::write(ROT_EPSILON, &epsilon.to_le_bytes());
    let mut c = Ctx::zeroed();
    c.x = core::array::from_fn(|i| (i as u64 + 1) << 32);
    c.x[31] = base;
    c.x[24] = base + 512;
    c.fpcr = 1 << 24;
    c.fpsr = 0x80;
    let diagonal: f32 = if zero_angle { 4.0 } else { 1.0 };
    for i in [0, 20, 40] {
        fake::write(c.x[24] + ROT_PREVIOUS as u64 + i, &diagonal.to_le_bytes());
        fake::write(c.x[24] + ROT_LATEST as u64 + i, &1.0f32.to_le_bytes());
    }
    for (offset, source) in ROT_SPILLS {
        fake::write(base + offset as u64, &[0xa5; 4]);
        c.vreg[source] = [source as u64, u64::MAX];
    }
    fake::write(base + ROT_FRAME_WORD as u64, &7u32.to_le_bytes());
    c
}

fn translated(c: &mut Ctx, zero_angle: bool) {
    for (offset, source) in ROT_SPILLS {
        fake::write(c.x[31] + offset as u64, &(c.vreg[source][0] as u32).to_le_bytes());
    }
    let comparison_word = c.vreg[11][0] as u32;
    c.vreg[..18].fill([0; 2]);
    c.vreg[24..28].fill([0; 2]);
    let relative_w = if zero_angle { (13.0f64 / 4.0).sqrt() } else { 1.0 };
    c.vreg[0][0] = relative_w.to_bits();
    c.vreg[5][0] = if zero_angle { 100.0f64.to_bits() } else { 0 };
    c.vreg[7][0] = 1.0f64.to_bits();
    c.vreg[11][0] = comparison_word.into();
    c.vreg[12][0] = 0.25f64.to_bits();
    c.vreg[15][0] = 7;
    for (i, word) in THRESHOLDS {
        c.x[i] = word.into();
    }
    c.x[10] = if zero_angle { ROT_EPSILON_PAGE } else { f64::INFINITY.to_bits() };
    c.n = 0;
    c.z = u8::from(!zero_angle);
    c.c = 1;
    c.v = 0;
}

#[test]
fn answers_both_exits_and_compares_all_three_spills() {
    if !has_fma_kernel() {
        return;
    }
    let _lock = TEST.lock().unwrap();
    for base in [1 << 36, WINDOW - 4096] {
        for zero_angle in [false, true] {
            let mut c = sample(base, "1", zero_angle);
            let old_int = c.x;
            let old_vec = c.vreg;
            let taken = fire(COUNTER.1, &mut c);
            if zero_angle {
                assert_eq!(taken, 0);
                assert_eq!(c.x, old_int);
                assert_eq!(c.vreg, old_vec);
                assert!(fake::marks().is_empty());
                assert_eq!(fire("bounds.rotationZero", &mut c), 1);
                assert_eq!(fire("bounds.rotationZero", &mut c), 0);
            } else {
                assert_eq!(taken, 1);
            }
            for (offset, source) in ROT_SPILLS {
                assert_eq!(fake::read(base + offset as u64, 4), (source as u32).to_le_bytes());
            }
            assert_eq!(
                fake::marks(),
                [(base + ROT_SPILLS[1].0 as u64, (ROT_SPILLS[0].0 + 4 - ROT_SPILLS[1].0) as u64)]
            );
            assert_eq!(c.fpsr, 0x80);
            assert_eq!(c.vreg[8][1], 0);
            let mut c = sample(base, "check", zero_angle);
            let before = stats::rotation_checks();
            assert_eq!(fire(COUNTER.1, &mut c), 0);
            assert!(fake::marks().is_empty());
            translated(&mut c, zero_angle);
            fire(if zero_angle { "bounds.rotationZeroEnd" } else { "bounds.rotationAcosEnd" }, &mut c);
            // A path through the arc cosine later passes the other comparison site.
            fire("bounds.rotationZeroEnd", &mut c);
            let after = stats::rotation_checks();
            assert_eq!(after, [before[0] + 1, before[1] + 1, before[2]]);
        }
    }
}

#[test]
fn a_build_without_fma_leaves_an_ordinary_rotation_to_translation() {
    if has_fma_kernel() {
        return;
    }
    let _lock = TEST.lock().unwrap();
    let mut c = sample(1 << 36, "1", false);
    assert_eq!(fire(COUNTER.1, &mut c), 0);
    assert_eq!(fire("bounds.rotationZero", &mut c), 0);
    assert!(fake::marks().is_empty());
}

#[test]
fn unsupported_inputs_and_image_outputs_decline_before_writing_anything() {
    let _lock = TEST.lock().unwrap();
    let base = 1 << 36;
    for reason in 0..7 {
        let mut c = sample(base, "1", true);
        match reason {
            0 => c.fpcr = 1 << 25,
            1 => c.x[9] |= 1,
            2 => c.x[24] = u64::MAX,
            3 => fake::write(c.x[24] + ROT_OBJECT_WORD as u64, &f32::NAN.to_le_bytes()),
            4 => fake::write(c.x[24] + ROT_PREVIOUS as u64, &f32::INFINITY.to_le_bytes()),
            5 => c.x[24] = c.x[31] + ROT_SPILLS[0].0 as u64 - ROT_OBJECT_WORD as u64,
            _ => {
                let last = base + ROT_SPILLS[2].0 as u64;
                fake::set_image_span(last + 3, last + 4);
            }
        }
        let args = (c.x, c.vreg, c.fpsr);
        assert_eq!(fire(COUNTER.1, &mut c), 0);
        assert_eq!(fire("bounds.rotationZero", &mut c), 0);
        assert_eq!((c.x, c.vreg, c.fpsr), args);
        assert!(fake::marks().is_empty());
    }
}

unsafe extern "C" fn broken_axis(args: &Args, result: &mut ResultBits) -> i32 {
    // SAFETY: same input and output references as the real kernel.
    let answered = unsafe { bounds_rot_80021ca0(args, result) };
    result.axis[2] ^= 1;
    answered
}

#[test]
fn planted_axis_fault_and_independent_lifted_differences_are_logged() {
    if !has_fma_kernel() {
        return;
    }
    let _lock = TEST.lock().unwrap();
    let base = 1 << 36;
    let mut c = sample(base, "check", false);
    CORRUPT_UPPER.set(true);
    KERNEL.set(broken_axis);
    fire(COUNTER.1, &mut c);
    KERNEL.set(bounds_rot_80021ca0);
    CORRUPT_UPPER.set(false);
    translated(&mut c, false);
    fake::write(base + ROT_SPILLS[1].0 as u64, &[0x76; 4]);
    c.vreg[18][0] ^= 1;
    c.x[25] ^= 1;
    c.x[29] ^= 1;
    c.fpsr ^= 1;
    fire("bounds.rotationAcosEnd", &mut c);
    let logs = fake::log_lines();
    for name in [
        "v10 host",
        "v8 host",
        "frame byte[4]",
        "frame byte[5]",
        "frame byte[6]",
        "frame byte[7]",
        "v18 host",
        "x25 host",
        "x29 host",
        "FPSR host",
    ] {
        assert!(logs.iter().any(|(_, msg)| msg.contains(&format!("MISMATCH {name}"))), "{name}");
    }
    assert_eq!(c.vreg[10][0], 0);
    assert_eq!(fake::read(base + ROT_SPILLS[1].0 as u64, 4), [0x76; 4]);
}

#[test]
fn wrong_exit_is_compared_once_and_abandoned_predictions_remain_counted() {
    if !has_fma_kernel() {
        return;
    }
    let _lock = TEST.lock().unwrap();
    let before = stats::rotation_checks();
    std::thread::spawn(|| {
        let mut c = sample(1 << 36, "check", false);
        fire(COUNTER.1, &mut c);
        fire(COUNTER.1, &mut c);
        let initial = (c.vreg, c.x);
        translated(&mut c, false);
        fire("bounds.rotationZeroEnd", &mut c);
        fire("bounds.rotationAcosEnd", &mut c);
        assert!(fake::log_lines().iter().any(|(_, msg)| msg.contains("MISMATCH exit")));
        (c.vreg, c.x) = initial;
        fire(COUNTER.1, &mut c);
    })
    .join()
    .unwrap();
    let after = stats::rotation_checks();
    assert_eq!(after, [before[0] + 3, before[1] + 1, before[2] + 1]);
}

unsafe extern "C" fn seen_rotation(args: &Args, result: &mut ResultBits) -> i32 {
    crate::tests::SEEN.set(native_hook::fp::mxcsr());
    // SAFETY: the callback's local structures, as the real kernel takes them.
    unsafe { bounds_rot_80021ca0(args, result) }
}

#[cfg(target_arch = "x86_64")]
#[test]
fn on_a_game_threads_float_control_the_kernel_runs_at_its_proofs_and_the_callers_comes_back() {
    use crate::tests::{AtWord, GAME_WORD, SEEN};
    use native_hook::fp::{DEFAULT, mxcsr};
    let _lock = TEST.lock().unwrap();
    KERNEL.set(seen_rotation);
    let base = 1 << 36;
    let mut got = Vec::new();
    for word in [DEFAULT, GAME_WORD] {
        let mut c = sample(base, "1", false);
        SEEN.set(0);
        let at = AtWord::set(word);
        let taken = fire(COUNTER.1, &mut c);
        let after = mxcsr();
        drop(at);
        assert_eq!(after, word, "the caller's word back");
        assert_eq!(SEEN.get(), DEFAULT | (word & 0x3f), "the kernel entered at the default");
        // (a build without FMA: the kernel declines, nothing written)
        assert_eq!(taken, i32::from(has_fma_kernel()));
        got.push((fake::marks(), fake::read(base, 4096), c.x, c.vreg, c.fpsr, c.n, c.z, c.c, c.v));
    }
    KERNEL.set(bounds_rot_80021ca0);
    assert!(got[0] == got[1], "the same answer and bytes at {GAME_WORD:#x} as at {DEFAULT:#x}");
}
