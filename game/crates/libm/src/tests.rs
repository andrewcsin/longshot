use super::*;

fn cpu_can_answer() -> bool {
    let mut out = [0; 2];
    // A baseline CPU must decline even exp(0), before entering any vendored function.
    let reason = unsafe { ls_libm_eval(1, 0, 0, 0, out.as_mut_ptr()) };
    assert!(reason == 0 || reason == 1);
    reason == 0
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
    let old = STATS.get(1, MISMATCH);
    assert_eq!(unsafe { dispatch(&raw mut c, ENTRY, 1, Mode::Check, true) }, 1);
    assert_eq!(STATS.get(1, MISMATCH), old + 1);
    assert_eq!(c.vreg[0][0], 0);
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
    let old = STATS.get(SINCOS, MISMATCH);
    assert_eq!(unsafe { dispatch(&raw mut c, ENTRY, SINCOS, Mode::Check, true) }, 1);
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
    assert_eq!(STATS.get(SINCOS, MISMATCH), old + 1);
    assert_eq!(host_sys::fake::read(B, 4), [0; 4]);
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
    if !cpu_can_answer() { return; }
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
