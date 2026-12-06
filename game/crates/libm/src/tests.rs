use super::*;

fn cpu_can_answer() -> bool {
    let mut out = [0; 2];
    // A baseline CPU must decline even exp(0), before entering any vendored function.
    let reason = unsafe { ls_libm_eval(1, 0, 0, 0, out.as_mut_ptr()) };
    assert!(reason == 0 || reason == 1);
    if reason == 1 {
        eprintln!("skipping v3 numerical cases on this CPU; native calls decline");
    }
    reason == 0
}

/// This thread's counts flushed into the totals.
fn flushed() {
    LOCAL.with_borrow_mut(|local| local.0.flush(&STATS));
}

#[test]
fn check_reads_the_declared_result_and_keeps_the_lifted_answer() {
    if !cpu_can_answer() {
        return;
    }
    const ENTRY: u64 = 0x8100_0000;
    host_sys::fake::reset();
    host_sys::fake::add_function(ENTRY, |_| host_sys::call::CallResult { x0: 123, s0: 0.0, s1: 9.0 });
    let mut c = Ctx::zeroed();
    c.fpsr = 0x0800_0003;
    // exp(0) = 1. Plant zero in the lifted stand-in.
    flushed();
    let old = STATS.get(1, MISMATCH);
    assert_eq!(unsafe { dispatch(&raw mut c, ENTRY, 1, Mode::Check, true) }, 1);
    flushed();
    assert_eq!(STATS.get(1, MISMATCH), old + 1);
    assert_eq!(c.vreg[0][0], 0);
    let logs = host_sys::fake::log_lines();
    assert!(
        logs.iter().any(|(_, l)| l.contains("expf mismatch fpcr=0x0 input=00000000 native=3f800000 lifted=00000000"))
    );
    assert_eq!(unsafe { dispatch(&raw mut c, ENTRY, 1, Mode::Check, true) }, 1);
    assert_eq!(host_sys::fake::log_lines(), logs);
    assert_eq!(c.x[0], 123);
    assert_eq!(c.fpsr, 0x0800_0003);
}

#[test]
fn sincos_checks_only_the_two_guest_words() {
    if !cpu_can_answer() {
        return;
    }
    const A: u64 = 1 << 36;
    const B: u64 = (1 << 39) - 5;
    const ENTRY: u64 = 0x8100_0200;
    host_sys::fake::reset();
    host_sys::fake::map(A, 8);
    host_sys::fake::map(B, 5);
    let mut c = Ctx::zeroed();
    c.x[0] = A + 1;
    c.x[1] = B;
    c.fpsr = 1 << 27;
    assert_eq!(unsafe { dispatch(&raw mut c, ENTRY, SINCOS, Mode::On, true) }, 1);
    assert_eq!(host_sys::fake::read(A + 1, 4), 0u32.to_le_bytes());
    assert_eq!(host_sys::fake::read(B, 4), 1.0f32.to_le_bytes());
    assert_eq!(host_sys::fake::marks(), [(A + 1, 4), (B, 4)]);
    host_sys::fake::add_function(ENTRY, |args| {
        host_sys::fake::write_u32(args[0], 0);
        host_sys::fake::write_u32(args[1], 1.0f32.to_bits());
        host_sys::call::CallResult { x0: 42, s0: 9.0, s1: 3.0 }
    });
    flushed();
    let old = STATS.get(SINCOS, MISMATCH);
    assert_eq!(unsafe { dispatch(&raw mut c, ENTRY, SINCOS, Mode::Check, true) }, 1);
    flushed();
    assert_eq!(STATS.get(SINCOS, MISMATCH), old);
    assert_eq!(c.vreg[0][0], u64::from(9.0f32.to_bits()));
    assert_eq!(c.fpsr, 1 << 27);
    // A fault only in the second store must count and the lifted bytes must survive.
    host_sys::fake::add_function(ENTRY, |args| {
        assert_eq!(host_sys::fake::read(args[0], 4), [0xa5; 4]);
        assert_eq!(host_sys::fake::read(args[1], 4), [0x5a; 4]);
        host_sys::fake::write_u32(args[0], 0);
        host_sys::fake::write_u32(args[1], 0);
        host_sys::call::CallResult::default()
    });
    c.x[0] = A + 1;
    c.x[1] = B;
    c.vreg[0] = [0, 0];
    host_sys::fake::write(A + 1, &[0xa5; 4]);
    host_sys::fake::write(B, &[0x5a; 4]);
    assert_eq!(unsafe { dispatch(&raw mut c, ENTRY, SINCOS, Mode::Check, true) }, 1);
    flushed();
    assert_eq!(STATS.get(SINCOS, MISMATCH), old + 1);
    assert_eq!(host_sys::fake::read(B, 4), [0; 4]);
    assert!(host_sys::fake::log_lines().iter().any(|(_, l)| {
        l.contains("sincosf mismatch fpcr=0x0 input=00000000 native=00000000 3f800000 lifted=00000000 00000000")
    }));
}

#[test]
fn declines_preserve_registers_and_guest_memory() {
    const BASE: u64 = 1 << 36;
    host_sys::fake::reset();
    host_sys::fake::map(BASE, 8);
    host_sys::fake::write(BASE, &[0x5a; 8]);
    let mut c = Ctx::zeroed();
    c.vreg[0] = [0, u64::MAX];
    c.x[0] = BASE;
    for b in [BASE, BASE + 2, (1 << 39) - 1] {
        c.x[1] = b;
        assert_eq!(unsafe { dispatch(&raw mut c, 0, SINCOS, Mode::On, true) }, 0);
    }
    c.fpcr = 1 << 25;
    assert_eq!(unsafe { dispatch(&raw mut c, 0, 1, Mode::On, true) }, 0);
    assert_eq!(c.vreg[0], [0, u64::MAX]);
    assert_eq!(host_sys::fake::read(BASE, 8), [0x5a; 8]);
    assert!(host_sys::fake::marks().is_empty());
}

#[test]
fn nested_checks_follow_the_context() {
    let mut first = Ctx::zeroed();
    let mut second = Ctx::zeroed();
    let outer = Comparison::enter(&raw mut first).unwrap();
    assert!(Comparison::enter(&raw mut first).is_none());
    assert!(Comparison::enter(&raw mut second).is_some());
    drop(outer);
    assert!(Comparison::enter(&raw mut first).is_some());
}

#[test]
fn sincos_declines_if_either_word_meets_the_loaded_image() {
    if !cpu_can_answer() {
        return;
    }
    const BASE: u64 = 1 << 36;
    host_sys::fake::reset();
    host_sys::fake::map(BASE, 40);
    host_sys::fake::set_image_span(BASE + 8, BASE + 24);
    for (a, b) in [(5, 32), (32, 23), (12, 32)] {
        host_sys::fake::write(BASE, &[0xa5; 40]);
        let mut c = Ctx::zeroed();
        c.x[0] = BASE + a;
        c.x[1] = BASE + b;
        assert_eq!(unsafe { dispatch(&raw mut c, 0, SINCOS, Mode::On, true) }, 0);
        assert_eq!(host_sys::fake::read(BASE, 40), [0xa5; 40]);
        assert!(host_sys::fake::marks().is_empty());
    }
    let mut c = Ctx::zeroed();
    c.x[0] = BASE + 4;
    c.x[1] = BASE + 24;
    assert_eq!(unsafe { dispatch(&raw mut c, 0, SINCOS, Mode::On, true) }, 1);
}

#[test]
fn declines_cover_both_operands_and_preserve_the_outputs() {
    unsafe extern "C" {
        fn ls_libm_eval_on(cpu: i32, id: u32, fpcr: u64, a: u64, b: u64, out: *mut u64) -> i32;
    }
    let init = [41, 42];
    let mut out = init;
    for id in 0..EXPORTS.len() as u32 {
        assert_eq!(unsafe { ls_libm_eval_on(0, id, 0, 0, 0, out.as_mut_ptr()) }, 1);
        assert_eq!(out, init);
    }
    if !cpu_can_answer() {
        return;
    }
    let nan = u64::from(f32::NAN.to_bits());
    let one = u64::from(1.0f32.to_bits());
    let minus = u64::from((-1.0f32).to_bits());
    let fz = 1 << 24;
    for (id, mode, a, b, why) in [
        (1, 1 << 22, 0, 0, 2),
        (7, 0, minus, 0, 3),
        (0, 0, nan, one, 4),
        (0, 0, one, nan, 4),
        (8, 0, one, nan, 4),
        (6, 0, f64::NAN.to_bits(), 0, 4),
        (3, fz, 1, 0, 5),
        (8, fz, one, 1, 5),
        (9, 0, minus, 0, 6),
        (3, fz, 0, 0, 7),
        (2, fz, u64::from((-126.0f32).to_bits()), 0, 7),
    ] {
        assert_eq!(unsafe { ls_libm_eval(id, mode, a, b, out.as_mut_ptr()) }, why);
        assert_eq!(out, init);
    }
}

#[test]
fn scalar_results_and_binary_argument_order() {
    if !cpu_can_answer() {
        return;
    }
    let mut c = Ctx::zeroed();
    for (id, a, b, result) in [
        (0, 2.0f32, 10.0f32, 1024.0f32),
        (0, 10.0, 2.0, 100.0),
        (2, 3.0, 0.0, 8.0),
        (10, 8.0, 0.0, 3.0),
        (8, 1.0, 0.0, std::f32::consts::FRAC_PI_2),
    ] {
        c.vreg[0] = [u64::from(a.to_bits()) | (u64::MAX << 32), u64::MAX];
        c.vreg[1][0] = u64::from(b.to_bits());
        assert_eq!(unsafe { dispatch(&raw mut c, 0, id, Mode::On, false) }, 1);
        assert_eq!(c.vreg[0], [u64::from(result.to_bits()), 0]);
    }
    c.vreg[0] = [0, u64::MAX];
    assert_eq!(unsafe { dispatch(&raw mut c, 0, ACOS, Mode::On, false) }, 1);
    assert_eq!(c.vreg[0], [std::f64::consts::FRAC_PI_2.to_bits(), 0]);
}

#[test]
fn off_and_missing_lift_leave_the_scalar_context_alone() {
    host_sys::fake::reset();
    for mode in [Mode::Off, Mode::Check] {
        let mut c = Ctx::zeroed();
        c.vreg[0] = [0, u64::MAX];
        c.fpsr = 0x91;
        assert_eq!(unsafe { dispatch(&raw mut c, 0x8000_0800, 1, mode, true) }, 0);
        assert_eq!(c.vreg[0], [0, u64::MAX]);
        assert_eq!(c.fpsr, 0x91);
    }
}

#[test]
fn mxcsr_is_restored_on_answers_and_after_a_computed_decline() {
    if !cpu_can_answer() {
        return;
    }
    fn read() -> u32 {
        let mut word: u32 = 0;
        unsafe {
            core::arch::asm!("stmxcsr [{}]", in(reg) &mut word, options(nostack, preserves_flags));
        }
        word
    }
    unsafe fn write(word: u32) {
        unsafe {
            core::arch::asm!("ldmxcsr [{}]", in(reg) &word, options(nostack, preserves_flags));
        }
    }
    let saved = read();
    for (id, mode, why) in [(1, 0, 0), (3, 1 << 24, 7)] {
        let changed = 0xffe5; // masked traps, toward zero, DAZ/FTZ and sticky flags
        let mut out = [0; 2];
        unsafe {
            write(changed);
        }
        let reason = unsafe { ls_libm_eval(id, mode, 0, 0, out.as_mut_ptr()) };
        let actual = read();
        unsafe {
            write(saved);
        }
        assert_eq!((reason, actual), (why, changed));
    }
}

#[test]
fn ffi_enum_order_matches_the_rust_tables() {
    let header = include_str!("../maths.h");
    let names = |tag: &str| {
        let start = header.split_once(&format!("enum {tag} {{")).unwrap().1;
        start
            .split_once('}')
            .unwrap()
            .0
            .split(',')
            .map(|s| s.trim().strip_prefix("LM_").unwrap().to_lowercase().replace('_', "-"))
            .collect::<Vec<_>>()
    };
    let mut exports = names("LibmExport");
    assert_eq!(exports.pop().as_deref(), Some("count"));
    assert_eq!(exports, EXPORTS);
    let mut reasons = names("LibmResult");
    assert_eq!(reasons[0], "answer");
    reasons[0] = "answered".into();
    assert_eq!(reasons, COUNTS[..OFF]);
}

#[test]
fn diagnostic_counts_flush_and_log_during_calls() {
    use native_hook::stats::{FLUSH_CALLS, LOG_NS};
    host_sys::fake::reset();
    let mut c = Ctx::zeroed();
    c.fpcr = 1 << 22;
    let id = 11;
    let reason = if cpu_can_answer() { 2 } else { 1 };
    let previous = STATS.get(id, reason);
    host_sys::fake::set_now(1);
    let mut calls = |n| {
        for _ in 0..n {
            assert_eq!(unsafe { dispatch(&raw mut c, 0, id, Mode::On, true) }, 0);
        }
    };
    calls(FLUSH_CALLS - 1);
    assert_eq!(STATS.get(id, reason), previous);
    calls(1);
    assert_eq!(STATS.get(id, reason), previous + i64::from(FLUSH_CALLS));
    host_sys::fake::set_now(2 * LOG_NS);
    calls(FLUSH_CALLS);
    assert!(host_sys::fake::log_lines().iter().any(|(_, s)| s.contains("log10f:")));
}
