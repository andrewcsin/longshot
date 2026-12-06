use std::sync::{Mutex, mpsc};

use game_sites::{Handler, SiteId};
use host_sys::{Ctx, call::CallResult, fake};

use super::*;

const HEAP: u64 = 1 << 36;
const WINDOW_END: u64 = 1 << 39;
const FPCR_FZ: u64 = 1 << 24;
const FPCR_DN: u64 = 1 << 25;

static LOCK: Mutex<()> = Mutex::new(());

fn start() -> std::sync::MutexGuard<'static, ()> {
    let guard = LOCK.lock().unwrap_or_else(std::sync::PoisonError::into_inner);
    fake::reset();
    TEST_KERNEL.set(vis_box_80029240);
    stats::reset();
    guard
}

fn input(volume: u64, bounds: u64) -> Ctx {
    let mut raw = Ctx::zeroed();
    for (i, value) in raw.x.iter_mut().enumerate() {
        *value = 1000 + i as u64;
    }
    for (i, value) in raw.vreg.iter_mut().enumerate() {
        *value = [2000 + i as u64, 3000 + i as u64];
    }
    raw.x[VOLUME_ARG] = volume;
    raw.x[BOX_ARG] = bounds;
    raw.fpsr = 1 << 27;
    raw.n = 1;
    raw.c = 1;
    raw
}

fn run(raw: &mut Ctx) -> i32 {
    run_in_mode(Mode::On, raw)
}

fn run_in_mode(mode: Mode, raw: &mut Ctx) -> i32 {
    // The fake only needs a SiteCx; the callback does not use its site ID.
    let site = SiteId::all().next().unwrap();
    Handler::Fn(box_test_callback(mode).unwrap()).run_for_test(site, raw)
}

fn state(raw: &Ctx) -> Regs {
    // SAFETY: this test owns raw and only copies it while the callback is idle.
    unsafe { Regs::load(raw) }
}

fn unchanged_except_result(before: &Regs, raw: &Ctx, result: u64) {
    let after = state(raw);
    let mut expect = before.x;
    expect[VISIBLE_RESULT] = result;
    assert_eq!(after.x, expect);
    assert_eq!(after.v, before.v);
    assert_eq!(after.fpcr, before.fpcr);
    assert_eq!(after.fpsr, before.fpsr);
    assert_eq!(after.nzcv, before.nzcv);
}

#[test]
fn answers_at_both_ends_of_the_guest_heap() {
    let _guard = start();
    for base in [HEAP, WINDOW_END - 0x1000] {
        fake::map(base, 0x1000);
        let box_at = base + 0x1000 - BOX_BYTES;
        fake::write_u32(base + BOX_WORD as u64, 1);
        let mut raw = input(base, box_at);
        raw.fpcr = FPCR_FZ;
        let before = state(&raw);
        let bytes = fake::read(base, 0x1000);
        assert_eq!(run(&mut raw), 1);
        unchanged_except_result(&before, &raw, 1);
        assert_eq!(fake::read(base, 0x1000), bytes);

        fake::write_u32(base, 1.0_f32.to_bits());
        raw.x[VOLUME_ARG] = base;
        assert_eq!(run(&mut raw), 1);
        unchanged_except_result(&before, &raw, 0);
        assert!(fake::marks().is_empty());
    }
}

#[test]
fn declines_unsupported_calls_without_writing() {
    let _guard = start();
    fake::map(HEAP, VOLUME_BYTES as usize);
    let box_at = HEAP + 0x1000;
    fake::map(box_at, BOX_BYTES as usize);
    let mut raw = input(HEAP, box_at);

    raw.fpcr = FPCR_DN;
    let before = state(&raw);
    assert_eq!(run(&mut raw), 0);
    unchanged_except_result(&before, &raw, HEAP);

    // One plane, so the routine reads the box.
    fake::write_u32(HEAP + PLANE_COUNT as u64, 1);
    for (volume, bounds) in [(u64::MAX - 3, box_at), (HEAP, WINDOW_END - BOX_BYTES + 1)] {
        raw = input(volume, bounds);
        let before = state(&raw);
        assert_eq!(run(&mut raw), 0);
        unchanged_except_result(&before, &raw, volume);
    }

    // The seventh plane crosses the end of the real guest window, unless an earlier plane culls the box.
    let volume_at = WINDOW_END - VOLUME_BYTES;
    fake::map(volume_at, VOLUME_BYTES as usize);
    raw = input(volume_at, box_at);
    fake::write_u32(volume_at + PLANE_COUNT as u64, 7);
    let before = state(&raw);
    let bytes = fake::read(volume_at, VOLUME_BYTES as usize);
    assert_eq!(run(&mut raw), 0);
    unchanged_except_result(&before, &raw, volume_at);
    assert_eq!(fake::read(volume_at, VOLUME_BYTES as usize), bytes);

    fake::write_u32(volume_at + FIRST_PLANE_END - 4, 1.0_f32.to_bits());
    assert_eq!(run(&mut raw), 1);
    unchanged_except_result(&before, &raw, 0);
    end(Mode::On);
    let log = fake::log_lines();
    for detail in ["guest FPCR", "volume range", "box range", "plane range"] {
        assert!(log.iter().any(|(_, line)| line.starts_with("visibility declines box test") && line.contains(detail)));
    }
}

#[test]
fn answers_without_the_box_the_routine_skips_and_declines_one_it_reads_in_the_null_page() {
    let _guard = start();
    fake::map(HEAP, VOLUME_BYTES as usize);
    let box_at = NULL_PAGE_END - BOX_BYTES;
    fake::map(box_at, BOX_BYTES as usize);
    let mut raw = input(HEAP, box_at);
    let before = state(&raw);
    assert_eq!(run(&mut raw), 1);
    unchanged_except_result(&before, &raw, 1);

    fake::write_u32(HEAP + PLANE_COUNT as u64, 1);
    raw = input(HEAP, box_at);
    let before = state(&raw);
    assert_eq!(run(&mut raw), 0);
    unchanged_except_result(&before, &raw, HEAP);
}

/// Maps the plane's 20 bytes alone, its distance `d`.
fn map_plane(volume: u64, plane: u64, d: f32) {
    let at = volume + FIRST_PLANE + plane * PLANE_STRIDE;
    fake::map(at, (FIRST_PLANE_END - FIRST_PLANE) as usize);
    fake::write_u32(at + 0x10, d.to_bits());
}

// Each case maps only the bytes the routine reads for its input: a read of any other byte finds nothing in the fake,
// and the call would be declined.
#[test]
fn reads_only_what_the_routine_reads() {
    let _guard = start();
    let words = PLANE_COUNT as u64;
    let words_bytes = VOLUME_BYTES as usize - PLANE_COUNT;

    // No box test and no plane: the count and the box word.
    let volume = HEAP;
    fake::map(volume + words, words_bytes);
    let mut raw = input(volume, HEAP + 0x8000);
    let before = state(&raw);
    assert_eq!(run(&mut raw), 1);
    unchanged_except_result(&before, &raw, 1);

    // The volume's minimum lies past the model's maximum: the box word, `Vmin` and `Bmax`, not the count.
    let volume = HEAP + 0x1000;
    let box_at = volume + 0x800;
    fake::map(volume, CORNER_BYTES);
    fake::map(volume + BOX_WORD as u64, 4);
    fake::map(box_at + CORNER_BYTES as u64, CORNER_BYTES);
    fake::write_u32(volume, 1.0_f32.to_bits());
    fake::write_u32(volume + BOX_WORD as u64, 1);
    raw = input(volume, box_at);
    let before = state(&raw);
    assert_eq!(run(&mut raw), 1);
    unchanged_except_result(&before, &raw, 0);

    // The model's minimum lies past the volume's maximum: both boxes whole, none of the twelve planes nor the count.
    let volume = HEAP + 0x1a00;
    let box_at = volume + 0x200;
    fake::map(volume, 2 * CORNER_BYTES);
    fake::map(volume + BOX_WORD as u64, 4);
    fake::map(box_at, BOX_BYTES as usize);
    fake::write_u32(box_at, 1.0_f32.to_bits());
    fake::write_u32(box_at + CORNER_BYTES as u64, 2.0_f32.to_bits());
    fake::write_u32(volume + BOX_WORD as u64, 1);
    raw = input(volume, box_at);
    let before = state(&raw);
    assert_eq!(run(&mut raw), 1);
    unchanged_except_result(&before, &raw, 0);

    // The third of twelve planes culls: the planes up to it.
    let volume = HEAP + 0x2000;
    let box_at = volume + 0x800;
    fake::map(volume + words, words_bytes);
    fake::map(box_at, BOX_BYTES as usize);
    fake::write_u32(volume + PLANE_COUNT as u64, 12);
    map_plane(volume, 0, -1.0);
    map_plane(volume, 1, 0.0);
    map_plane(volume, 2, 1.0);
    raw = input(volume, box_at);
    let before = state(&raw);
    assert_eq!(run(&mut raw), 1);
    unchanged_except_result(&before, &raw, 0);

    // Nine planes, past the volume's six: the seventh lies over the count and the box word.
    let volume = HEAP + 0x3000;
    let box_at = volume + 0x800;
    fake::map(volume + words, (FIRST_PLANE_END + 6 * PLANE_STRIDE) as usize - PLANE_COUNT);
    fake::map(box_at, BOX_BYTES as usize);
    fake::write_u32(volume + PLANE_COUNT as u64, 9);
    for plane in (0..6).chain(7..9) {
        map_plane(volume, plane, 0.0);
    }
    raw = input(volume, box_at);
    let before = state(&raw);
    assert_eq!(run(&mut raw), 1);
    unchanged_except_result(&before, &raw, 1);

    fake::write_u32(volume + FIRST_PLANE + 8 * PLANE_STRIDE + 0x10, 1.0_f32.to_bits());
    raw.x[VOLUME_ARG] = volume;
    assert_eq!(run(&mut raw), 1);
    unchanged_except_result(&before, &raw, 0);
    assert!(fake::marks().is_empty());
}

#[test]
fn declines_a_count_past_the_plane_limit_where_it_reaches_the_limit() {
    let _guard = start();
    let words = PLANE_COUNT as u64;
    let box_at = HEAP + 0x8000;
    fake::map(HEAP, 0x1000);
    fake::map(box_at, BOX_BYTES as usize);
    fake::write_u32(HEAP + words, MAX_PLANES as u32 + 1);
    let mut raw = input(HEAP, box_at);
    let before = state(&raw);
    assert_eq!(run(&mut raw), 0);
    unchanged_except_result(&before, &raw, HEAP);

    fake::write_u32(HEAP + FIRST_PLANE + (MAX_PLANES - 1) * PLANE_STRIDE + 0x10, 1.0_f32.to_bits());
    assert_eq!(run(&mut raw), 1);
    unchanged_except_result(&before, &raw, 0);
}

#[test]
fn defers_a_product_that_rounds_up_to_the_minimum_normal_with_fz() {
    let _guard = start();
    fake::map(HEAP, 0x1000);
    let box_at = HEAP + 0x200;
    fake::write_u32(HEAP + PLANE_COUNT as u64, 1);
    fake::write_u32(HEAP + FIRST_PLANE, f32::MIN_POSITIVE.to_bits());
    fake::write_u32(box_at, 1.0_f32.to_bits() - 1);
    let mut raw = input(HEAP, box_at);
    assert_eq!(run(&mut raw), 1);
    assert_eq!(raw.x[VISIBLE_RESULT], 0);

    raw.x[VOLUME_ARG] = HEAP;
    raw.fpcr = FPCR_FZ;
    let before = state(&raw);
    assert_eq!(run(&mut raw), 0);
    unchanged_except_result(&before, &raw, HEAP);
    end(Mode::On);
    assert!(fake::log_lines().iter().any(|(_, line)| line.contains("FZ rounding boundary (kernel): calls 1")));
}

#[test]
fn answers_an_fz_underflow_below_the_rounding_boundary() {
    let _guard = start();
    fake::map(HEAP, 0x1000);
    let box_at = HEAP + 0x200;
    fake::write_u32(HEAP + PLANE_COUNT as u64, 1);
    fake::write_u32(HEAP + FIRST_PLANE, f32::MIN_POSITIVE.to_bits());
    fake::write_u32(box_at, 0.5_f32.to_bits());
    let mut raw = input(HEAP, box_at);
    let before = state(&raw);
    assert_eq!(run(&mut raw), 1);
    unchanged_except_result(&before, &raw, 0);

    raw.x[VOLUME_ARG] = HEAP;
    raw.fpcr = FPCR_FZ;
    let before = state(&raw);
    assert_eq!(run(&mut raw), 1);
    unchanged_except_result(&before, &raw, 1);
}

unsafe extern "C" fn flipped_result(v: *const u8, n: u64, b: *const u8, fz: c_int, out: *mut BoxResult) -> c_int {
    // SAFETY: this test substitute has the real kernel's contract.
    let done = unsafe { vis_box_80029240(v, n, b, fz, out) };
    if done != 0 {
        // SAFETY: the real kernel just filled this writable result.
        unsafe { (*out).visible ^= 1 };
    }
    done
}

#[test]
fn check_keeps_the_lift_and_catches_a_planted_fault() {
    let _guard = start();
    fake::map(HEAP, 0x1000);
    let box_at = HEAP + 0x200;
    // One plane the box lies on, so the kernel decides the answer.
    fake::write_u32(HEAP + PLANE_COUNT as u64, 1);
    let mut raw = input(HEAP, box_at);
    assert_eq!(run_in_mode(Mode::Check, &mut raw), 0, "the fake has no lifted test yet");
    assert_eq!(raw.x[VISIBLE_RESULT], HEAP);

    fake::add_function(BOX_TEST, move |args| {
        assert_eq!((args[VOLUME_ARG], args[BOX_ARG]), (HEAP, box_at));
        assert_eq!(run_in_mode(Mode::Check, &mut input(HEAP, box_at)), 0, "the nested entry must run lifted");
        CallResult { x0: 1, s0: 3.0, s1: 5.0 }
    });
    assert_eq!(run_in_mode(Mode::Check, &mut raw), 1);
    assert_eq!(raw.x[VISIBLE_RESULT], 1);
    assert!(!fake::log_lines().iter().any(|(_, line)| line.contains("MISMATCH")));

    TEST_KERNEL.set(flipped_result);
    for _ in 0..3 {
        raw.x[VOLUME_ARG] = HEAP;
        let before = state(&raw);
        assert_eq!(run_in_mode(Mode::Check, &mut raw), 1);
        assert_eq!(raw.x[VISIBLE_RESULT], 1);
        assert_eq!(raw.fpsr, before.fpsr);
    }
    end(Mode::Check);
    let log = fake::log_lines();
    assert_eq!(log.iter().filter(|(_, line)| line.contains("MISMATCH (return): host 0, lifted 1")).count(), 1);
    assert!(log.iter().any(|(_, line)| line.contains("compared 4, not compared 1, MISMATCHES 3")));
}

#[test]
fn check_detects_preserved_and_carried_state_changes() {
    let _guard = start();
    let before = state(&input(HEAP, HEAP + 0x200));
    let mut lifted = before.clone();
    lifted.x[VISIBLE_RESULT] = 1;
    lifted.v[0][0] ^= 1;
    assert!(!compare_answer(&before, &lifted, 1));

    // fake::run can change only the integer and scalar-vector results. Plant preserved-state faults in its snapshot.
    lifted.fpsr ^= 1;
    assert!(compare_answer(&before, &lifted, 1));
    assert!(fake::log_lines().iter().any(|(_, line)| line.contains("MISMATCH: FPSR")));
    lifted.fpsr = before.fpsr;

    lifted.x[19] ^= 1;
    assert!(compare_answer(&before, &lifted, 1));
    lifted.x[19] = before.x[19];

    stats::reset();
    lifted.v[18][1] ^= 1;
    assert!(compare_answer(&before, &lifted, 1));
    assert!(fake::log_lines().iter().any(|(_, line)| line.contains("MISMATCH: v18")));
}

#[test]
fn off_requests_no_callback() {
    assert!(box_test_callback(Mode::Off).is_none());
}

#[test]
fn shutdown_counts_include_calls_from_live_and_joined_workers() {
    let _guard = start();
    let (ready_tx, ready_rx) = mpsc::channel();
    let (stop_tx, stop_rx) = mpsc::channel();
    let worker = std::thread::spawn(move || {
        fake::map(HEAP, 0x1000);
        let box_at = HEAP + 0x200;
        assert_eq!(run(&mut input(HEAP, box_at)), 1);
        let mut declined = input(HEAP, box_at);
        declined.fpcr = FPCR_DN;
        assert_eq!(run(&mut declined), 0);
        ready_tx.send(()).unwrap();
        let _ = stop_rx.recv();
    });
    ready_rx.recv().unwrap();
    end(Mode::On);
    let while_live = fake::log_lines().len();
    stop_tx.send(()).unwrap();
    worker.join().unwrap();
    end(Mode::On);
    let log = fake::log_lines();
    for report in [&log[..while_live], &log[while_live..]] {
        assert!(report.iter().any(|(_, line)| line.contains("box test: calls 2 (native 1, declined 1)")));
        assert!(report.iter().any(|(_, line)| line.contains("guest FPCR call: calls 1")));
    }
}
