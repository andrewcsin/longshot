use std::sync::{Mutex, MutexGuard, mpsc};

use game_sites::{Handler, SiteId};
use host_sys::{Ctx, call::CallResult, fake};

use crate::{MODE, SWITCH, UNREAD, callbacks, end, layout::*, leaves, stats};

const HEAP: u64 = 1 << 36;
const TOP: u64 = (1 << 39) - 0x1000;
const OUTSIDE: u64 = 1 << 39;
const OUT: u64 = TOP + 0x100;
const TRANSFORM: u64 = HEAP + 0x200;
const INPUT: u64 = HEAP + 0x300;
const EMPTY_BOX: [f32; 8] = [6.0, 7.0, 8.0, 9.0, 1.0, 2.0, 3.0, 4.0];
const UNIT_QUAT: [f32; 4] = [0.0, 0.0, 0.0, 1.0];
const IDENTITY: [f32; 12] = [1.0, 0.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 0.0, 1.0, 0.0];

/// A test's hold on the shared state. libtest runs each test on a thread of its own, and a thread's table goes into the
/// totals when the thread ends, after the test has let go: so the table is emptied first, before the lock goes.
struct Test {
    _lock: MutexGuard<'static, ()>,
}

impl Drop for Test {
    fn drop(&mut self) {
        stats::reset_thread();
    }
}

fn setup(value: &str) -> Test {
    static TEST: Mutex<()> = Mutex::new(());
    let lock = TEST.lock().unwrap_or_else(std::sync::PoisonError::into_inner);
    fake::reset();
    fake::set_switch(SWITCH, value);
    MODE.store(UNREAD, std::sync::atomic::Ordering::Relaxed);
    stats::reset();
    crate::damping::reset_report();
    // (a build whose patches write none of the leaves' code: each test that wants another sets it)
    host_sys::info::set_exefs_writes(Some(vec![]));
    forget_code();
    Test { _lock: lock }
}

fn forget_code() {
    for code in [&leaves::BOX_CODE, &leaves::MATRIX_CODE, &leaves::MATRIX_COPY_CODE, &leaves::POINT_CODE] {
        code.forget();
    }
}

fn map() {
    fake::map(HEAP, 0x1000);
    fake::map(TOP, 0x1000);
    fake::map(CONSTANTS_PTR, 8);
    fake::write_u64(CONSTANTS_PTR, HEAP);
    fake::write(HEAP + HALF, &bytes([0.5, 0.5]));
}

// The unwired callbacks only use the context. run_for_test requires a site ID to construct it: any site will do.
fn offline_site() -> SiteId {
    SiteId::all().next().expect("a site")
}

fn bytes(values: impl IntoIterator<Item = f32>) -> Vec<u8> {
    values.into_iter().flat_map(f32::to_le_bytes).collect()
}

fn entry(site: &str) -> &'static crate::Entry {
    crate::GROUPS.iter().flat_map(|group| group.entries).find(|entry| entry.name == site).unwrap()
}

// No piece is wired (since main's #2235): each test drives a leaf through the handler its mode would install. They use
// the context without inspecting the site ID.
fn run(site: &str, context: &mut Ctx) -> i32 {
    let entry = entry(site);
    assert!(!entry.wired);
    entry.handler(crate::mode(), false).run_for_test(offline_site(), context)
}

fn context(args: [u64; 3], fz: bool) -> Ctx {
    let mut ctx = Ctx::zeroed();
    ctx.x[..3].copy_from_slice(&args);
    ctx.x[19] = 42;
    ctx.x[31] = TOP;
    ctx.vreg[8] = [23, 57];
    ctx.n = 1;
    ctx.fpcr = u64::from(fz) << 24;
    ctx.fpsr = 1 << 27;
    ctx
}

#[test]
fn each_entry_answers_and_declines() {
    let _lock = setup("1");
    map();
    for (site, input_args, output_arg, expected) in [
        ("glue.matrixQuat", [OUT, TRANSFORM, 0], ARG_0, bytes(UNIT_QUAT)),
        ("glue.matrixQuatCopy", [OUT, TRANSFORM, 0], ARG_0, bytes(UNIT_QUAT)),
        ("glue.boxTransform", [TRANSFORM, INPUT, OUT], ARG_2, bytes(EMPTY_BOX)),
        ("glue.qsPoint", [OUT, TRANSFORM, INPUT], ARG_0, bytes([5.0, 7.0, 9.0, 0.0])),
    ] {
        match site {
            "glue.boxTransform" => fake::write(INPUT, &bytes(EMPTY_BOX)),
            "glue.qsPoint" => {
                fake::write(TRANSFORM, &bytes([4.0, 5.0, 6.0, 0.0, 0.0, 0.0, 0.0, 1.0, 1.0, 1.0, 1.0, 1.0]));
                fake::write(INPUT, &bytes([1.0, 2.0, 3.0, 0.0]));
            }
            _ => fake::write(TRANSFORM, &bytes(IDENTITY)),
        }
        fake::write(OUT, &[0xa5; BOX_BYTES]);
        let mut ctx = context(input_args, true);
        let mut rejected = context(input_args, false);
        rejected.x[output_arg] = OUTSIDE;
        let before_marks = fake::marks().len();
        assert_eq!(run(site, &mut rejected), 0, "{site}");
        assert_eq!(fake::marks().len(), before_marks);
        assert_eq!(fake::read(OUT, BOX_BYTES), [0xa5; BOX_BYTES]);

        let before = (ctx.x, ctx.vreg, ctx.n, ctx.fpcr, ctx.fpsr);
        assert_eq!(run(site, &mut ctx), 1, "{site}");
        assert_eq!((ctx.x, ctx.vreg, ctx.n, ctx.fpcr, ctx.fpsr), before);
        assert_eq!(fake::read(OUT, expected.len()), expected, "{site}");
        assert_eq!(fake::marks().last(), Some(&(OUT, expected.len() as u64)));
    }
    stats::end_as_wired();
    let lines = fake::log_lines().into_iter().map(|(_, line)| line).collect::<Vec<_>>().join("\n");
    assert!(lines.contains("matrix-quat: calls 4, answered 2, declined 2"), "{lines}");
    assert!(lines.contains("guest range call: calls 2"), "{lines}");
}

#[test]
fn patched_or_unknown_code_runs_translated() {
    let _lock = setup("1");
    map();
    for (site, entry, code, args, input, expected) in [
        (
            "glue.boxTransform",
            BOX_TRANSFORM,
            BOX_TRANSFORM_CODE,
            [TRANSFORM, INPUT, OUT],
            EMPTY_BOX.to_vec(),
            EMPTY_BOX.to_vec(),
        ),
        ("glue.matrixQuat", MATRIX_QUAT, MATRIX_QUAT_CODE, [OUT, TRANSFORM, 0], IDENTITY.to_vec(), UNIT_QUAT.to_vec()),
    ] {
        let at = if entry == BOX_TRANSFORM { INPUT } else { TRANSFORM };
        let end = entry + code;
        for (writes, answers) in [
            (Some(vec![(end - 1, end)]), false),
            (None, false),
            (Some(vec![(end, end + 1)]), true),
            (Some(vec![]), true),
        ] {
            fake::write(at, &bytes(input.iter().copied()));
            fake::write(OUT, &[0xa5; BOX_BYTES]);
            let marks = fake::marks().len();
            host_sys::info::set_exefs_writes(writes.clone());
            forget_code();
            assert_eq!(run(site, &mut context(args, true)), i32::from(answers), "{site} {writes:x?}");
            if answers {
                assert_eq!(fake::read(OUT, 4 * expected.len()), bytes(expected.iter().copied()), "{site}");
            } else {
                assert_eq!(fake::read(OUT, BOX_BYTES), [0xa5; BOX_BYTES], "{site} {writes:x?}");
                assert_eq!(fake::marks().len(), marks, "{site} {writes:x?}");
            }
        }
    }
    stats::end_as_wired();
    let lines = fake::log_lines().into_iter().map(|(_, line)| line).collect::<Vec<_>>().join(
        "
",
    );
    assert!(lines.contains("box-transform: calls 4, answered 2, declined 2"), "{lines}");
    assert!(lines.contains("matrix-quat: calls 4, answered 2, declined 2"), "{lines}");
    assert!(lines.contains("patched or unknown code call: calls 2"), "{lines}");
}

#[test]
fn check_mode_leaves_patched_code_to_the_translation() {
    let _lock = setup("check");
    map();
    fake::write(TRANSFORM, &bytes(IDENTITY));
    fake::write(OUT, &[0xa5; VECTOR_BYTES]);
    host_sys::info::set_exefs_writes(Some(vec![(MATRIX_QUAT, MATRIX_QUAT + 1)]));
    // (no lifted function is added: a call that went on to compare would fail to run it)
    assert_eq!(run("glue.matrixQuat", &mut context([OUT, TRANSFORM, 0], true)), 0);
    assert_eq!(fake::read(OUT, VECTOR_BYTES), [0xa5; VECTOR_BYTES]);
    stats::end_as_wired();
    let lines = fake::log_lines().into_iter().map(|(_, line)| line).collect::<Vec<_>>().join(
        "
",
    );
    assert!(lines.contains("patched or unknown code"), "{lines}");
    assert!(!lines.contains("check unavailable"), "{lines}");
}

#[test]
fn populated_box_uses_both_pairs_from_the_vector_table() {
    let _lock = setup("1");
    map();
    // Put the constants and different adjacent values at their fixture offsets independently of the hook's layout.
    fake::write(HEAP + 0x150, &bytes([0.25, 0.75, 0.375]));
    fake::write(HEAP + 0x50, &bytes([1.0, 2.0, 4.0]));
    fake::write(TRANSFORM, &bytes(IDENTITY.into_iter().chain([10.0, 20.0, 30.0, 40.0, 1.0, 2.0, 3.0])));
    fake::write(INPUT, &bytes([-2.0, -4.0, -6.0, 0.0, 4.0, 8.0, 12.0, 0.0]));
    let mut ctx = context([TRANSFORM, INPUT, OUT], true);
    assert_eq!(run("glue.boxTransform", &mut ctx), 1);
    // The transformed centre is [11.5, 25, 34.5, 43] and the biased extent is [2.5, 11, 5.5, 2].
    assert_eq!(fake::read(OUT, BOX_BYTES), bytes([9.0, 14.0, 29.0, 41.0, 14.0, 36.0, 40.0, 45.0]));
}

#[test]
fn unavailable_vector_table_pointer_declines_before_writing() {
    let _lock = setup("1");
    fake::map(HEAP, 0x1000);
    fake::map(TOP, 0x1000);
    fake::write(OUT, &[0xa5; BOX_BYTES]);
    // (the box at INPUT is all zeros: not empty, so the routine reads the table)
    for (site, args) in [("glue.boxTransform", [TRANSFORM, INPUT, OUT]), ("glue.qsPoint", [OUT, TRANSFORM, INPUT])] {
        assert_eq!(run(site, &mut context(args, true)), 0, "{site}");
        assert_eq!(fake::read(OUT, BOX_BYTES), [0xa5; BOX_BYTES]);
        assert!(fake::marks().is_empty());
    }
}

#[test]
fn empty_box_is_copied_without_the_vector_table() {
    // The routine copies an empty box before it reads the table's slot (SPEC 3.2): the hook must not need it.
    let _lock = setup("1");
    fake::map(HEAP, 0x1000);
    fake::map(TOP, 0x1000);
    fake::write(INPUT, &bytes(EMPTY_BOX));
    fake::write(OUT, &[0xa5; BOX_BYTES]);
    let mut ctx = context([TRANSFORM, INPUT, OUT], true);
    assert_eq!(run("glue.boxTransform", &mut ctx), 1);
    assert_eq!(fake::read(OUT, BOX_BYTES), bytes(EMPTY_BOX));
    assert_eq!(fake::marks().last(), Some(&(OUT, BOX_BYTES as u64)));
}

#[test]
fn both_matrix_entries_and_qs_point_apply_a_half_turn() {
    let _lock = setup("1");
    map();
    let rotation = [-1.0, 0.0, 0.0, 0.0, 0.0, -1.0, 0.0, 0.0, 0.0, 0.0, 1.0, 0.0];
    fake::write(TRANSFORM, &bytes(rotation));
    let mut ctx = context([OUT, TRANSFORM, INPUT], false);
    for site in ["glue.matrixQuat", "glue.matrixQuatCopy"] {
        assert_eq!(run(site, &mut ctx), 1);
        assert_eq!(fake::read(OUT, VECTOR_BYTES), bytes([0.0, 0.0, 1.0, 0.0]));
    }

    fake::write(TRANSFORM, &bytes([4.0, 5.0, 6.0, 0.0, 0.0, 0.0, 1.0, 0.0, 1.0, 1.0, 1.0, 1.0]));
    fake::write(INPUT, &bytes([1.0, 2.0, 3.0, 0.0]));
    assert_eq!(run("glue.qsPoint", &mut ctx), 1);
    assert_eq!(fake::read(OUT, VECTOR_BYTES), bytes([3.0, 3.0, 9.0, 0.0]));
}

#[test]
fn output_image_float_mode_and_kernel_declines_preserve_guest_memory() {
    let _lock = setup("1");
    map();
    fake::write(TRANSFORM, &bytes(IDENTITY));
    fake::set_image_span(OUT - 8, OUT + 8);
    let mut ctx = context([OUT, TRANSFORM, 0], false);
    assert_eq!(run("glue.matrixQuat", &mut ctx), 0);
    fake::set_image_span(0, 0);
    ctx.fpcr = 1 << 25;
    assert_eq!(run("glue.matrixQuat", &mut ctx), 0);
    ctx.fpcr = 0;
    fake::write_u32(TRANSFORM, f32::NAN.to_bits());
    assert_eq!(run("glue.matrixQuat", &mut ctx), 0);
    assert_eq!(fake::read(OUT, VECTOR_BYTES), [0; VECTOR_BYTES]);
    assert!(fake::marks().is_empty());
    stats::end_as_wired();
    let lines = fake::log_lines().into_iter().map(|(_, line)| line).collect::<Vec<_>>().join("\n");
    for reason in ["FPCR", "output in the game image", "outside the kernel's exact class"] {
        assert!(lines.contains(reason), "{lines}");
    }
}

unsafe extern "C" fn drop_quaternion_store(_: *const u8, _: *mut u8, _: i32, _: *mut u32) -> i32 {
    1
}

#[test]
fn check_keeps_lifted_bytes_and_detects_a_missing_store() {
    let _lock = setup("check");
    map();
    fake::write(TRANSFORM, &bytes(IDENTITY));
    fake::add_function(MATRIX_QUAT, |args| {
        fake::write(args[0], &bytes(UNIT_QUAT));
        CallResult { x0: args[0], ..CallResult::default() }
    });
    let mut ctx = context([OUT, TRANSFORM, 0], true);
    assert_eq!(run("glue.matrixQuat", &mut ctx), 1);
    assert_eq!(fake::read(OUT, VECTOR_BYTES), bytes(UNIT_QUAT));
    assert!(!fake::log_lines().iter().any(|(_, line)| line.contains("check mismatch")));

    fake::write(OUT, &[0xa5; VECTOR_BYTES]);
    let original = leaves::QUAT.replace(drop_quaternion_store);
    let answer = run("glue.matrixQuat", &mut ctx);
    leaves::QUAT.set(original);
    assert_eq!(answer, 1);
    assert_eq!(fake::read(OUT, VECTOR_BYTES), bytes(UNIT_QUAT));
    assert!(fake::marks().is_empty());
    stats::end_as_wired();
    let lines = fake::log_lines().into_iter().map(|(_, line)| line).collect::<Vec<_>>().join("\n");
    assert!(lines.contains("matrix-quat check mismatch"), "{lines}");
    assert!(lines.contains("output byte"), "{lines}");
    assert!(lines.contains("compared 2, mismatches 1"), "{lines}");
}

#[test]
fn check_preserves_partial_box_aliasing() {
    let _lock = setup("check");
    map();
    fake::write(INPUT, &bytes(EMPTY_BOX));
    let expected = bytes([6.0, 7.0, 8.0, 9.0, 8.0, 9.0, 3.0, 4.0]);
    let lifted = expected.clone();
    fake::add_function(BOX_TRANSFORM, move |args| {
        fake::write(args[2], &lifted);
        CallResult::default()
    });
    let mut ctx = context([TRANSFORM, INPUT, INPUT + 8], true);
    assert_eq!(run("glue.boxTransform", &mut ctx), 1);
    assert_eq!(fake::read(INPUT + 8, BOX_BYTES), expected);
    stats::end_as_wired();
    let lines = fake::log_lines().into_iter().map(|(_, line)| line).collect::<Vec<_>>().join("\n");
    assert!(lines.contains("box-transform: calls 1, answered 1, declined 0, compared 1, mismatches 0"), "{lines}");
}

#[test]
fn ab_off_runs_the_lift() {
    let _lock = setup("1");
    map();
    fake::write(TRANSFORM, &bytes(IDENTITY));
    let callback = entry("glue.matrixQuat").ab.clone();
    fake::set_ab(SWITCH, Some(0));
    assert_eq!(callback.run_for_test(offline_site(), &mut context([OUT, TRANSFORM, 0], false)), 0);
    assert!(fake::marks().is_empty());
    fake::set_ab(SWITCH, None);
    assert_eq!(callback.run_for_test(offline_site(), &mut context([OUT, TRANSFORM, 0], false)), 1);
}

#[test]
fn no_glue_entry_is_installed() {
    // Since main's #2235 its lift is faster than every geometry kernel, and damping is held: no site, no callback, and
    // no report at the end, whatever the switch says.
    for site in [
        "glue.boxTransform",
        "glue.matrixQuat",
        "glue.matrixQuatCopy",
        "glue.qsPoint",
        "glue.damping",
        "glue.dampingStep",
        "glue.dampingEnd",
    ] {
        assert!(SiteId::by_name(site).is_none(), "{site} would add a flag check to the lift");
    }
    assert!(crate::GROUPS.iter().flat_map(|group| group.entries).all(|entry| !entry.wired));
    for mode in ["0", "1", "check"] {
        let _lock = setup(mode);
        fake::set_switch("HOS_AB", "HOS_NATIVE_GLUE=0");
        fake::set_switch("HOS_FRAME_COST", "1");
        assert!(callbacks().is_empty(), "HOS_NATIVE_GLUE={mode}");
        end();
        assert!(fake::log_lines().is_empty(), "HOS_NATIVE_GLUE={mode}: {:?}", fake::log_lines());
    }
}

#[test]
fn frame_cost_counts_a_leaf_through_the_dispatcher() {
    let _lock = setup("1");
    let leaf = entry("glue.matrixQuat").on.clone();
    assert!(matches!(leaf, Handler::C(_)));
    let counted = crate::counted(leaf);
    assert!(matches!(counted, Handler::Shared(_)));

    map();
    fake::write(TRANSFORM, &bytes(IDENTITY));
    assert_eq!(counted.run_for_test(offline_site(), &mut context([OUT, TRANSFORM, 0], false)), 1);
    assert_eq!(fake::read(OUT, VECTOR_BYTES), bytes(UNIT_QUAT));
}

#[test]
fn end_counts_live_and_finished_workers_once() {
    let _lock = setup("1");
    let (ready, wait_for_call) = mpsc::channel();
    let (stop, wait_for_stop) = mpsc::channel();
    let worker = std::thread::spawn(move || {
        assert_eq!(run("glue.matrixQuat", &mut context([OUTSIDE, TRANSFORM, 0], false)), 0);
        ready.send(()).unwrap();
        wait_for_stop.recv().unwrap();
    });
    wait_for_call.recv().unwrap();
    stats::end_as_wired();
    stop.send(()).unwrap();
    worker.join().unwrap();
    stats::end_as_wired();
    // Each thread adds its counts to the totals every 256 calls and when it exits, with no lock: a worker still running
    // at the first end has not added its one call yet, and the end after it exits counts that call once.
    let lines = fake::log_lines();
    let with = |text: &str| lines.iter().filter(|(_, line)| line.contains(text)).count();
    assert_eq!(with("matrix-quat: calls 0, answered 0, declined 0"), 1);
    assert_eq!(with("matrix-quat: calls 1, answered 0, declined 1"), 1);
}

/// The float control (MXCSR) the spied quaternion kernel was entered at, and the real kernel it calls.
#[cfg(target_arch = "x86_64")]
mod float_control {
    use std::cell::Cell;

    thread_local! {
        pub(super) static ENTRY: Cell<Option<u32>> = const { Cell::new(None) };
        pub(super) static REAL: Cell<Option<crate::leaves::QuatKernel>> = const { Cell::new(None) };
    }

    pub(super) unsafe extern "C" fn spy(matrix: *const u8, out: *mut u8, fz: i32, fpsr: *mut u32) -> i32 {
        ENTRY.set(Some(native_hook::fp::mxcsr()));
        // SAFETY: the hook's own arguments, passed on to the real kernel.
        unsafe { REAL.get().expect("the real kernel")(matrix, out, fz, fpsr) }
    }
}

/// A game thread's MXCSR under FZ since #2235 (FTZ and DAZ), with two sticky flags raised.
#[cfg(target_arch = "x86_64")]
const GAME_THREAD: u32 = 0x9FC0 | 0x21;

/// Runs `site` on a fresh `make()` context with the thread's MXCSR at `word`: the answer, the output bytes, the word
/// the thread had after the hook, and the control word the quaternion kernel was entered at (if it ran).
#[cfg(target_arch = "x86_64")]
fn at_word(site: &str, word: u32, make: impl Fn() -> Ctx) -> (i32, Vec<u8>, u32, Option<u32>) {
    use native_hook::fp::{mxcsr, set_mxcsr};
    fake::write(OUT, &[0xa5; BOX_BYTES]);
    let mut ctx = make();
    float_control::ENTRY.set(None);
    let start = mxcsr();
    // SAFETY: valid words; the test thread's own word is put back below.
    unsafe { set_mxcsr(word) };
    let answer = run(site, &mut ctx);
    let after = mxcsr();
    // SAFETY: the word the test thread had.
    unsafe { set_mxcsr(start) };
    (answer, fake::read(OUT, BOX_BYTES), after, float_control::ENTRY.get().map(|w| w & !0x3F))
}

#[cfg(target_arch = "x86_64")]
#[test]
fn a_game_threads_float_control_gives_the_kernels_answer_at_the_default() {
    use native_hook::fp::DEFAULT;
    let _lock = setup("1");
    map();
    float_control::REAL.set(Some(leaves::QUAT.get()));
    let original = leaves::QUAT.replace(float_control::spy);
    // populated_box_uses_both_pairs_from_the_vector_table's box (FZ on), and the half turn of
    // both_matrix_entries_and_qs_point_apply_a_half_turn (FZ off, and on)
    fake::write(HEAP + 0x150, &bytes([0.25, 0.75, 0.375]));
    fake::write(HEAP + 0x50, &bytes([1.0, 2.0, 4.0]));
    fake::write(TRANSFORM, &bytes(IDENTITY.into_iter().chain([10.0, 20.0, 30.0, 40.0, 1.0, 2.0, 3.0])));
    fake::write(INPUT, &bytes([-2.0, -4.0, -6.0, 0.0, 4.0, 8.0, 12.0, 0.0]));
    let boxed = at_word("glue.boxTransform", DEFAULT, || context([TRANSFORM, INPUT, OUT], true));
    assert_eq!(boxed.1, bytes([9.0, 14.0, 29.0, 41.0, 14.0, 36.0, 40.0, 45.0]));
    let game = at_word("glue.boxTransform", GAME_THREAD, || context([TRANSFORM, INPUT, OUT], true));
    assert_eq!((game.0, &game.1), (boxed.0, &boxed.1), "the box at a game thread's word");
    assert_eq!(game.2, GAME_THREAD, "the caller's word back after the box");

    fake::write(TRANSFORM, &bytes([-1.0, 0.0, 0.0, 0.0, 0.0, -1.0, 0.0, 0.0, 0.0, 0.0, 1.0, 0.0]));
    for fz in [false, true] {
        let quat = at_word("glue.matrixQuat", DEFAULT, || context([OUT, TRANSFORM, 0], fz));
        assert_eq!((quat.0, &quat.1[..VECTOR_BYTES]), (1, &bytes([0.0, 0.0, 1.0, 0.0])[..]));
        let game = at_word("glue.matrixQuat", GAME_THREAD, || context([OUT, TRANSFORM, 0], fz));
        assert_eq!((game.0, &game.1), (quat.0, &quat.1), "the quaternion at a game thread's word, FZ {fz}");
        assert_eq!(game.2, GAME_THREAD, "the caller's word back after the quaternion");
        assert_eq!(game.3, Some(DEFAULT), "the kernel entered at the default control word");
    }
    leaves::QUAT.set(original);
}

#[cfg(target_arch = "x86_64")]
#[test]
fn check_mode_predicts_at_the_default_and_runs_the_lift_at_the_game_threads_word() {
    use native_hook::fp::{DEFAULT, mxcsr};
    use std::sync::atomic::{AtomicU32, Ordering::Relaxed};
    static LIFTED: AtomicU32 = AtomicU32::new(0);
    let _lock = setup("check");
    map();
    float_control::REAL.set(Some(leaves::QUAT.get()));
    let original = leaves::QUAT.replace(float_control::spy);
    fake::write(TRANSFORM, &bytes(IDENTITY));
    fake::add_function(MATRIX_QUAT, |args| {
        LIFTED.store(mxcsr(), Relaxed);
        fake::write(args[0], &bytes(UNIT_QUAT));
        CallResult { x0: args[0], ..CallResult::default() }
    });
    let checked = at_word("glue.matrixQuat", GAME_THREAD, || context([OUT, TRANSFORM, 0], true));
    leaves::QUAT.set(original);
    assert_eq!((checked.0, &checked.1[..VECTOR_BYTES]), (1, &bytes(UNIT_QUAT)[..]));
    assert_eq!(checked.3, Some(DEFAULT), "the prediction's kernel entered at the default control word");
    assert_eq!(LIFTED.load(Relaxed) & !0x3F, GAME_THREAD & !0x3F, "the lifted run at the game thread's word");
    assert_eq!(checked.2, GAME_THREAD, "the caller's word back");
    stats::end_as_wired();
    let lines = fake::log_lines().into_iter().map(|(_, line)| line).collect::<Vec<_>>().join("\n");
    assert!(lines.contains("compared 1, mismatches 0"), "{lines}");
}

mod damping_tests {
    use super::*;
    use crate::{damping, layout::damping::*};

    const VELOCITY_DATA: u64 = HEAP + 0x180;
    const WEIGHT_DATA: u64 = HEAP + 0x200;
    const POSITION_DATA: u64 = HEAP + 0x280;
    const PREVIOUS_DATA: u64 = HEAP + 0x300;
    const SETTINGS_DATA: u64 = HEAP + 0x380;
    const FRAME_DATA: u64 = TOP + 0x800;
    const FIRST: [f32; 8] = [2.0, 4.0, 6.0, 8.0, -2.0, -4.0, -6.0, -8.0];
    const HALF: [f32; 8] = [1.0, 2.0, 3.0, 4.0, -1.0, -2.0, -3.0, -4.0];
    const ANCHOR: [f32; 3] = [16_777_216.0, 33_554_432.0, -16_777_216.0];

    // These tests drive the disabled group's handlers directly, without installing any of them.
    fn run(site: &str, context: &mut Ctx) -> i32 {
        let group = crate::GROUPS.iter().find(|group| matches!(group.piece, crate::Piece::Damping)).unwrap();
        let callback = group
            .entries
            .iter()
            .map(|entry| (entry.name, entry.on.clone()))
            .chain(group.observers.iter().map(|&(name, f)| (name, Handler::Fn(f))))
            .find_map(|(name, callback)| (name == site).then_some(callback))
            .unwrap();
        callback.run_for_test(offline_site(), context)
    }

    fn loop_frame() -> Ctx {
        fake::map(HEAP, 0x1000);
        fake::map(TOP, 0x1000);
        fake::write(VELOCITY_DATA, &bytes(FIRST));
        fake::write_u32(WEIGHT_DATA, 1.0_f32.to_bits());
        fake::write_u32(WEIGHT_DATA + RECORD, 1.0_f32.to_bits());
        fake::write(POSITION_DATA, &bytes([1.0, 1.0, -1.0, 0.0, 1.0, 1.0, -1.0, 0.0]));
        fake::write_u32(FRAME_DATA + INV_STEP as u64, 1.0_f32.to_bits());
        fake::write_u32(FRAME_DATA + ANCHOR_Y as u64, ANCHOR[1].to_bits());
        fake::write_u32(FRAME_DATA + ANCHOR_Z as u64, ANCHOR[2].to_bits());
        let mut cx = context([0; 3], true);
        cx.x[VELOCITY] = VELOCITY_DATA;
        cx.x[WEIGHT] = WEIGHT_DATA;
        cx.x[POSITION] = POSITION_DATA;
        cx.x[PREVIOUS] = PREVIOUS_DATA;
        cx.x[SETTINGS] = SETTINGS_DATA;
        cx.x[COUNT] = 2;
        cx.x[STACK] = FRAME_DATA;
        cx.x[FRAME_POINTER] = FRAME_DATA + 320;
        cx.vreg[ANCHOR_X] = [u64::from(ANCHOR[0].to_bits()), 0];
        cx.vreg[RESTORED_ANCHOR_X] = [4; 2];
        cx.vreg[POWER_A] = [u64::from(0.5_f32.to_bits()), 0];
        cx.vreg[POWER_B] = [u64::from(1.0_f32.to_bits()), 0];
        cx.vreg[ONE] = [u64::from(UNIT_BITS), 0];
        cx
    }

    fn run_step(cx: &mut Ctx) {
        for r in [VELOCITY, WEIGHT, POSITION, PREVIOUS] {
            cx.x[r] += RECORD;
        }
        cx.x[COUNT] -= 1;
        cx.vreg[RESTORED_ANCHOR_X] = [u64::from(ANCHOR[0].to_bits()), 0];
    }

    #[test]
    fn answer_preserves_the_live_frame_and_a_decline_stores_nothing() {
        let _lock = setup("1");
        let mut cx = loop_frame();
        cx.x[POSITION] = OUTSIDE;
        assert_eq!(run("glue.damping", &mut cx), 0);
        assert_eq!(fake::read(VELOCITY_DATA, 2 * RECORD as usize), bytes(FIRST));
        assert!(fake::marks().is_empty());
        cx.x[POSITION] = POSITION_DATA;
        cx.vreg[ONE] = [u64::from(2.0_f32.to_bits()), 0];
        assert_eq!(run("glue.damping", &mut cx), 0);
        assert_eq!(fake::read(VELOCITY_DATA, 2 * RECORD as usize), bytes(FIRST));
        assert!(fake::marks().is_empty());
        cx.vreg[ONE] = [u64::from(UNIT_BITS), 0];

        let before = (cx.x, cx.vreg, cx.fpsr, cx.n);
        assert_eq!(run("glue.damping", &mut cx), 1);
        let mut expected = context([0; 3], true);
        expected.x = before.0;
        expected.vreg = before.1;
        run_step(&mut expected);
        assert_eq!((cx.x, cx.vreg, cx.fpsr, cx.n), (expected.x, expected.vreg, before.2, before.3));
        // At these anchors each unit displacement rounds away, leaving just the damping of the velocity.
        assert_eq!(fake::read(VELOCITY_DATA, 2 * RECORD as usize), bytes(HALF));
        assert_eq!(fake::marks(), [(VELOCITY_DATA, 2 * RECORD)]);
    }

    unsafe extern "C" fn missing_write(_: *const damping::Call, done: *mut u32) -> i32 {
        // SAFETY: the hook passes its writable particle count to the kernel.
        unsafe { *done = 2 };
        1
    }

    #[test]
    fn check_detects_a_missing_velocity_write_and_counts_unpaired_predictions() {
        let _lock = setup("check");
        let mut cx = loop_frame();
        let original = damping::KERNEL.replace(missing_write);
        let got = run("glue.damping", &mut cx);
        damping::KERNEL.set(original);
        assert_eq!(got, 0);
        assert_eq!(fake::read(VELOCITY_DATA, 2 * RECORD as usize), bytes(FIRST));

        run_step(&mut cx);
        // A second arrival for a predicted particle runs entirely lifted.
        assert_eq!(run("glue.damping", &mut cx), 0);
        assert_eq!(run("glue.dampingStep", &mut cx), 0);
        fake::write(VELOCITY_DATA, &bytes(HALF));
        cx.x[COUNT] = 0;
        assert_eq!(run("glue.dampingEnd", &mut cx), 0);

        cx.x[VELOCITY] = VELOCITY_DATA;
        cx.x[WEIGHT] = WEIGHT_DATA;
        cx.x[POSITION] = POSITION_DATA;
        cx.x[PREVIOUS] = PREVIOUS_DATA;
        cx.x[COUNT] = 2;
        assert_eq!(run("glue.damping", &mut cx), 0);
        assert_eq!(run("glue.dampingEnd", &mut cx), 0);
        let lines = fake::log_lines().into_iter().map(|(_, line)| line).collect::<Vec<_>>().join("\n");
        assert!(lines.contains("damping check mismatch: velocity byte"), "{lines}");
        assert_eq!(stats::damping_check_counts(), [4, 1, 1, 1, 1]);
    }

    unsafe extern "C" fn one_unchanged_particle(_: *const damping::Call, done: *mut u32) -> i32 {
        // SAFETY: the hook passes its writable particle count to the kernel.
        unsafe { *done = 1 };
        1
    }

    #[test]
    fn check_counts_a_frame_difference_once_across_multiple_predictions() {
        let _lock = setup("check");
        let mut cx = loop_frame();
        cx.vreg[POWER_A] = [u64::from(1.0_f32.to_bits()), 0];
        cx.vreg[RESTORED_ANCHOR_X] = [u64::from(ANCHOR[0].to_bits()), 0];
        let original = damping::KERNEL.replace(one_unchanged_particle);
        for _ in 0..2 {
            assert_eq!(run("glue.damping", &mut cx), 0);
            assert_eq!(run("glue.dampingStep", &mut cx), 0);
            run_step(&mut cx);
        }
        damping::KERNEL.set(original);
        fake::write_u32(FRAME_DATA + INV_STEP as u64, 2.0_f32.to_bits());
        assert_eq!(run("glue.dampingEnd", &mut cx), 0);
        let lines = fake::log_lines().into_iter().map(|(_, line)| line).collect::<Vec<_>>().join("\n");
        assert!(lines.contains("damping check mismatch: stack frame"), "{lines}");
        assert_eq!(stats::damping_check_counts(), [2, 0, 2, 0, 1]);
    }
}
