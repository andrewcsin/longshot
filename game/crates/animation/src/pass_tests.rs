//! The model pass's hook on the stand-in host, game-free: a made-up model (one group, one layer whose clip is current,
//! its one result scattered into its skeleton's output bone), what the hook publishes (exactly the bytes the pass
//! writes) and what it reads, the declines and their reasons, its own switch and `HOS_AB`, check mode's compare and the
//! planted faults it must catch, the run lists it must refuse whole, the pass run lifted when a patch writes its code,
//! the counts' lines. The kernel's exactness against the game's pass is held offline, in an Arm emulator: it needs the
//! game.

use core::ffi::c_int;
use core::sync::atomic::Ordering::Relaxed;

use game_sites::{Handler, SiteId};
use host_sys::Ctx;
use host_sys::fake;

use crate::ffi::{self, PASS_MAX_RUNS, PASS_STORE_BYTES, PassCall, PassRun};
use crate::layout::{
    BLEND_FN, BLEND_QUAT_FN, BONES_CODE, CURVES_CODE, PASS_CODE, PASS_FN, PASS_LIBRARY, ROT_ROWS_CODE, ROT_ROWS_FN,
};
use crate::stats::{self, Piece, Reason, S};
use crate::{Mode, pass, test_start_pass};

/// The heap's start (64 GB) and just below the window's top (2^39), as in the other tests.
const HEAP: u64 = 1 << 36;
const TOP: u64 = (1 << 39) - 0x1_0000;

const MODEL: u64 = HEAP;
const CELLS: u64 = HEAP + 0x100;
const CELL: u64 = HEAP + 0x110;
const STATE: u64 = HEAP + 0x200;
const GROUP: u64 = HEAP + 0x300;
const IDS: u64 = HEAP + 0x320;
const DESC: u64 = HEAP + 0x380;
const LAYER: u64 = HEAP + 0x400;
const CLIP: u64 = LAYER + 24;
const METHODS: u64 = HEAP + 0x500;
const CLOCK: u64 = HEAP + 0x520;
const BINDING_WORDS: u64 = HEAP + 0x540;
const RESULTS: u64 = HEAP + 0x600;
const OBJ: u64 = HEAP + 0x700;
const VTABLE: u64 = HEAP + 0x7c0;
const SKEL: u64 = HEAP + 0x800;
const READY: u64 = HEAP + 0x900;
const ACC: u64 = HEAP + 0x1000;
const OUT: u64 = TOP + 0x100;
/// The stack pointer at the call: far from the data (the 64 KiB below it are the pass's frames).
const SP: u64 = HEAP + 0x100_0000;
/// The part of the game's image that holds the library's cells: one range of the window, as the loaded image is.
const IMAGE: (u64, u64) = (0x84ca_0000, 0x84cc_0000);
/// A primary class method (made up).
const CLASS_METHOD: u64 = 0x1234_5678;

/// The bindings word of the scattered result: bone 0's `scale`/`rotation` bits, and a quaternion at +32.
const RESULT_WORD: u32 = 0x0fb0_0000;

fn f32s(v: &[f32]) -> Vec<u8> {
    v.iter().flat_map(|f| f.to_le_bytes()).collect()
}

/// The model: mapped and written, its library cells pointing at made-up values.
fn model() {
    if host_sys::mem::range(HEAP, 1).is_none() {
        fake::map(HEAP, 0x1_0000);
        fake::map(TOP, 0x1_0000);
        fake::map(IMAGE.0, (IMAGE.1 - IMAGE.0) as usize);
    }
    fake::set_image_span(IMAGE.0, IMAGE.1);
    fake::write(HEAP, &[0; 0x2000]);
    fake::write(TOP, &[0; 0x1000]);
    fake::write_u64(PASS_LIBRARY.ready_cell, READY);
    fake::write(READY, &[1]);
    fake::write_u64(PASS_LIBRARY.primary_class_cell, CLASS_METHOD);
    fake::write_u64(PASS_LIBRARY.rotation_cells[0], ROT_ROWS_FN);
    fake::write_u64(MODEL + 40, CELLS);
    fake::write_u64(CELLS, CELL);
    fake::write_u64(CELL, OBJ);
    fake::write_u64(MODEL + 64, STATE);
    fake::write_u32(STATE + 8, 1);
    fake::write_u64(STATE + 16, GROUP);
    fake::write_u64(STATE + 24, ACC);
    fake::write_u32(STATE + 56, 1);
    fake::write_u64(STATE + 64, LAYER);
    fake::write_u32(STATE + 144, 1);
    fake::write_u64(STATE + 152, DESC);
    fake::write(DESC + 32, &[4]);
    fake::write(STATE + 244, &[0xee; 12]);
    fake::write_u32(GROUP, 1);
    fake::write_u64(GROUP + 8, IDS);
    fake::write(GROUP + 16, &1u16.to_le_bytes());
    fake::write(LAYER + 16, &f32s(&[1.0]));
    fake::write(LAYER + 172, &0x07e4u16.to_le_bytes());
    fake::write_u64(CLIP, METHODS);
    fake::write_u64(METHODS + 24, PASS_LIBRARY.sample_if_changed);
    fake::write_u64(CLIP + 8, CLOCK);
    fake::write(CLOCK, &f32s(&[0.5]));
    fake::write(CLIP + 64, &f32s(&[0.5]));
    fake::write_u64(CLIP + 72, RESULTS);
    fake::write_u64(CLIP + 88, BINDING_WORDS);
    fake::write(CLIP + 100, &1u16.to_le_bytes());
    fake::write_u32(BINDING_WORDS, 0);
    fake::write_u32(RESULTS, RESULT_WORD);
    fake::write(RESULTS + 4, &f32s(&[1.0, 1.0, 1.0, 1.0, 2.0, 3.0, 0.0, 0.0, 0.0, 0.0, 1.0]));
    fake::write_u64(OBJ, VTABLE);
    fake::write_u64(VTABLE, CLASS_METHOD);
    fake::write(OBJ + 18, &1u16.to_le_bytes());
    fake::write_u64(OBJ + 248, SKEL);
    fake::write_u64(SKEL + 24, OUT);
    fake::write(SKEL + 72, &1u16.to_le_bytes());
    fake::write(OUT, &[0xcc; 96]);
}

/// The pass's call on the model: `passes` asked for.
fn call(passes: u64) -> Ctx {
    model();
    let mut c = Ctx::zeroed();
    (c.x[0], c.x[1], c.x[2], c.x[31]) = (MODEL, MODEL, passes, SP);
    c.x[19] = 0x1919;
    c
}

fn run(c: &mut Ctx) -> i32 {
    let f = crate::callbacks().into_iter().find(|(s, _)| *s == "animation.pass").expect("the pass's callback").1;
    Handler::Fn(f).run_for_test(SiteId::by_name("animation.pass").expect("a site of the table"), c)
}

/// The output bone as the pass leaves it: its header word's scale and rotation bits from the result, the scale and
/// translation copied with a zero word after each, the rows from the rotation-rows kernel; bytes 4 to 15 as they were.
fn output_bone() -> Vec<u8> {
    let mut o = vec![0xccu8; 96];
    let old = u32::from_le_bytes([0xcc; 4]);
    o[..4].copy_from_slice(&((old & !0x0f80_0000) | (RESULT_WORD & 0x0f80_0000)).to_le_bytes());
    let res = fake::read(RESULTS, 48);
    o[16..28].copy_from_slice(&res[4..16]);
    o[28..32].fill(0);
    o[80..92].copy_from_slice(&res[16..28]);
    o[92..96].fill(0);
    let zero = [0u8; 20];
    // SAFETY: the result's 48 bytes, the 48 bytes of rows, two 20-byte (unread) coefficient tables.
    assert_eq!(unsafe { ffi::anim_rot_rows(res.as_ptr(), o[32..80].as_mut_ptr(), zero.as_ptr(), zero.as_ptr()) }, 1);
    o
}

/// The bytes the pass writes on the made-up model with all three passes asked: exactly these, no more.
fn written() -> Vec<(u64, u64)> {
    let mut w = vec![(LAYER + 172, 2), (OBJ + 18, 2), (STATE + 232, 8), (STATE + 244, 2), (OUT, 4), (OUT + 16, 80)];
    w.push((STATE + 255, 1));
    w.sort_unstable();
    w
}

#[test]
fn the_pass_publishes_exactly_the_bytes_it_writes() {
    let _g = test_start_pass(Mode::On);
    if !ffi::kernels_fma() {
        return; // (the rows kernel declines without FMA: a_pass_needing_a_leaf_this_build_lacks_is_declined)
    }
    let mut c = call(7);
    let entry = (c.x, c.vreg, c.fpsr);
    let want = output_bone();
    assert_eq!(run(&mut c), 1);
    assert_eq!((c.x, c.vreg, c.fpsr), entry, "nothing handed back but memory");
    assert_eq!(fake::read(LAYER + 172, 2), 0x0024u16.to_le_bytes(), "the layer's flags, bits 6 to 10 cleared");
    assert_eq!(fake::read(OBJ + 18, 2), 0x0101u16.to_le_bytes(), "the object's status, bit 8 set");
    assert_eq!(fake::read(STATE + 232, 8), OBJ.to_le_bytes());
    assert_eq!(fake::read(STATE + 244, 12), [0, 0, 0xee, 0xee, 0xee, 0xee, 0xee, 0xee, 0xee, 0xee, 0xee, 0]);
    assert_eq!(fake::read(OUT, 96), want);
    // (as byte ranges: a run stored in two parts is the same bytes)
    let mut published = pass::last_writes();
    published.sort_unstable();
    let mut merged: Vec<(u64, u64)> = Vec::new();
    for (a, n) in published {
        match merged.last_mut() {
            Some(m) if m.0 + m.1 == a => m.1 += n,
            _ => merged.push((a, n)),
        }
    }
    assert_eq!(merged, written());
    // every page the pass wrote marked for the write watch
    let marks = fake::marks();
    for (a, n) in written() {
        assert!(marks.iter().any(|&(m, k)| m >> 12 == a >> 12 && (a + n - 1) >> 12 == (m + k - 1) >> 12), "{a:#x}");
    }
    // the kernel's views: a few whole spans, each on the model's own pages (the image it reads in place, unasked)
    let reads = pass::last_reads();
    assert!(!reads.is_empty() && reads.len() <= 16, "{reads:x?}");
    let (views, runs) = pass::last_requests();
    assert_eq!(views, reads.len());
    assert!(runs >= written().len(), "a run at least for each range the pass writes: {runs}");
    let on = |a: u64, n: u64, lo: u64, len: u64| a >= lo && a + n <= lo + len;
    assert!(reads.iter().all(|&(a, n)| on(a, n, HEAP, 0x2000) || on(a, n, TOP, 0x1000)), "{reads:x?}");
    assert_eq!((stats::total(Piece::Pass, S::Calls), stats::total(Piece::Pass, S::Native)), (1, 1));
}

#[test]
fn a_null_state_answers_with_nothing_written() {
    let _g = test_start_pass(Mode::On);
    let mut c = call(7);
    fake::write_u64(MODEL + 64, 0);
    let before = fake::read(HEAP, 0x2000);
    assert_eq!(run(&mut c), 1);
    assert_eq!(fake::read(HEAP, 0x2000), before);
    assert!(pass::last_writes().is_empty() && fake::marks().is_empty());
}

#[test]
fn a_declined_pass_writes_nothing_and_says_why() {
    let _g = test_start_pass(Mode::On);
    let unchanged = |c: &mut Ctx| {
        // (each decline met afresh: a_model_whose_pass_declined_is_tried_again_every_eighth_call)
        pass::forget_declined();
        let (heap, top) = (fake::read(HEAP, 0x2000), fake::read(TOP, 0x1000));
        let x = c.x;
        assert_eq!(run(c), 0);
        assert_eq!((fake::read(HEAP, 0x2000), fake::read(TOP, 0x1000), c.x), (heap, top, x));
        assert!(fake::marks().is_empty());
    };
    // an observer on the bindings' source: game code to call
    let mut c = call(7);
    fake::write_u64(MODEL + 72, 0x1234);
    unchanged(&mut c);
    assert_eq!(stats::total_why(Piece::Pass, Reason::Kernel(5)), 1);
    // the class guard not ready
    let mut c = call(1);
    fake::write(READY, &[0]);
    unchanged(&mut c);
    assert_eq!(stats::total_why(Piece::Pass, Reason::Kernel(4)), 1);
    // the float-mode gate
    let mut c = call(7);
    c.fpcr = 1 << 22;
    unchanged(&mut c);
    assert_eq!(stats::total_why(Piece::Pass, Reason::Gate), 1);
    // the object in the game's main module: its status may not be written, so the answer's list is refused whole
    // (without FMA the rows kernel declines and the pass has no list: counted as a value, the interface's reason for
    // a library operation with one failure result)
    let mut c = call(7);
    fake::set_main_image(host_sys::info::MainImage { base: OBJ & !0xfff, size: 0x1000, code_end: OBJ & !0xfff });
    unchanged(&mut c);
    fake::set_main_image(host_sys::info::MainImage { base: 0, size: 0, code_end: 0 });
    let refused = if ffi::kernels_fma() { Reason::Output } else { Reason::Kernel(6) };
    assert_eq!(stats::total_why(Piece::Pass, refused), 1, "a run in the image refused");
    // the model's state in the pass's own stack frames
    let mut c = call(7);
    c.x[31] = STATE + 0x200;
    unchanged(&mut c);
    assert_eq!(stats::total_why(Piece::Pass, Reason::Kernel(1)), 1, "range: no view in the frame");
    // the pass's switch off for this call (HOS_AB)
    fake::set_ab("HOS_NATIVE_ANIMATION_PASS", Some(0));
    let mut c = call(7);
    unchanged(&mut c);
    fake::set_ab("HOS_NATIVE_ANIMATION_PASS", None);
    assert_eq!(stats::total_why(Piece::Pass, Reason::Ab), 1);
    assert_eq!((stats::total(Piece::Pass, S::Calls), stats::total(Piece::Pass, S::Native)), (6, 0));
}

#[test]
fn patched_or_unknown_code_runs_the_pass_translated() {
    let _g = test_start_pass(Mode::On);
    let spans = PASS_CODE.spans();
    // the pass itself first, then what its kernel stands in for: every span of the pieces it absorbs, the blends, and
    // the method entries its library names
    assert_eq!(spans[0].0, PASS_FN);
    for piece in [&ROT_ROWS_CODE, &CURVES_CODE, &BONES_CODE] {
        assert!(piece.spans().iter().all(|s| spans.contains(s)), "a piece the pass absorbs, span for span");
    }
    let l = &PASS_LIBRARY;
    let named = [l.sample_if_changed, l.sample_cached, l.rotation_rows, l.blend_angles, l.blend_quaternions];
    for f in named.into_iter().chain([BLEND_FN, BLEND_QUAT_FN]) {
        assert!(spans.iter().any(|s| s.0 == f), "{f:#x}");
    }
    assert!(spans.windows(2).skip(1).all(|w| w[0].0 + w[0].1 <= w[1].0), "in order, none over the next");
    let &(at, len) = spans.last().expect("a span");
    let end = at + len;
    // (the build's patch ranges, whether the pass answers, what the case is)
    let mut cases: Vec<_> =
        spans.iter().map(|&(a, n)| (Some(vec![(a + n - 1, a + n)]), false, "a patch of a span's last byte")).collect();
    cases.extend([
        (None, false, "a build that says nothing of its patches"),
        (Some(vec![(end, end + 1)]), true, "a patch of the byte after the last span"),
        (Some(Vec::new()), true, "no patch"),
    ]);
    for (ranges, stock, what) in cases {
        host_sys::info::set_exefs_writes(ranges);
        PASS_CODE.forget();
        let mut c = call(7);
        let (heap, top, x) = (fake::read(HEAP, 0x2000), fake::read(TOP, 0x1000), c.x);
        let marks = fake::marks().len();
        let answered = run(&mut c);
        if stock {
            assert_eq!(answered, i32::from(ffi::kernels_fma()), "{what}");
        } else {
            assert_eq!(answered, 0, "{what}");
            assert_eq!((fake::read(HEAP, 0x2000), fake::read(TOP, 0x1000), c.x), (heap, top, x), "{what}");
            assert_eq!(fake::marks().len(), marks, "{what}");
        }
    }
    assert_eq!(stats::total_why(Piece::Pass, Reason::Patched), spans.len() as i64 + 1);
    // in check mode too: declined before the kernel, nothing compared
    crate::PASS_MODE.store(Mode::Check as u8, Relaxed);
    host_sys::info::set_exefs_writes(None);
    PASS_CODE.forget();
    let mut c = call(7);
    assert_eq!(run(&mut c), 0);
    assert_eq!(stats::total_why(Piece::Pass, Reason::Patched), spans.len() as i64 + 2);
    assert_eq!(stats::total(Piece::Pass, S::Checked), 0);
}

#[test]
fn a_model_whose_pass_declined_is_tried_again_every_eighth_call() {
    let _g = test_start_pass(Mode::On);
    let run_with = |observer: u64| {
        let mut c = call(7);
        fake::write_u64(MODEL + 72, observer);
        run(&mut c)
    };
    // the kernel declines (an observer); the next seven calls run lifted without it; the ninth tries it again
    for _ in 0..9 {
        assert_eq!(run_with(0x1234), 0);
    }
    assert_eq!(stats::total_why(Piece::Pass, Reason::Kernel(5)), 2);
    assert_eq!(stats::total_why(Piece::Pass, Reason::Again), 7);
    assert!(fake::marks().is_empty());
    // a passing reason (the class guard) is tried again at the next call
    pass::forget_declined();
    let mut c = call(7);
    fake::write(READY, &[0]);
    assert_eq!(run(&mut c), 0);
    let mut c = call(7);
    fake::write(READY, &[0]);
    assert_eq!(run(&mut c), 0);
    assert_eq!(stats::total_why(Piece::Pass, Reason::Kernel(4)), 2);
    if !ffi::kernels_fma() {
        return;
    }
    // the observer gone: lifted until the next try, then answered, and the model forgotten
    let _ = run_with(0x1234);
    for _ in 0..7 {
        assert_eq!(run_with(0), 0);
    }
    assert_eq!(run_with(0), 1);
    assert_eq!(run_with(0), 1);
    assert_eq!(stats::total_why(Piece::Pass, Reason::Again), 14);
    // check mode runs the kernel on every call
    crate::PASS_MODE.store(Mode::Check as u8, Relaxed);
    let _ = run_with(0x1234);
    let _ = run_with(0x1234);
    assert_eq!(stats::total_why(Piece::Pass, Reason::Again), 14);
}

#[test]
fn the_pass_has_its_own_switch() {
    let _g = test_start_pass(Mode::On);
    let names = || crate::callbacks().into_iter().map(|(s, _)| s).collect::<Vec<_>>();
    assert_eq!(names(), ["animation.pass"], "the leaf pieces off, the pass on");
    crate::MODE.store(Mode::On as u8, Relaxed);
    assert_eq!(names().len(), 6);
    crate::PASS_MODE.store(Mode::Off as u8, Relaxed);
    assert!(!names().contains(&"animation.pass"));
    crate::MODE.store(Mode::Off as u8, Relaxed);
    assert!(names().is_empty());
    crate::PASS_MODE.store(0xff, Relaxed);
    fake::set_switch("HOS_NATIVE_ANIMATION_PASS", "0");
    assert_eq!(crate::pass_mode(), Mode::Off);
    crate::PASS_MODE.store(0xff, Relaxed);
    fake::set_switch("HOS_NATIVE_ANIMATION_PASS", "check");
    assert_eq!(crate::pass_mode(), Mode::Check);
}

/// A lifted stand-in for the pass: writes `regions` (address, bytes).
fn lifted(regions: Vec<(u64, Vec<u8>)>) {
    fake::add_function(PASS_FN, move |_| {
        for (a, b) in &regions {
            fake::write(*a, b);
        }
        host_sys::call::CallResult { x0: 0, s0: 0.0, s1: 0.0 }
    });
}

/// The call's list, as the kernel left it.
fn list<'a>(call: &PassCall, runs: u32) -> &'a mut [PassRun] {
    // SAFETY: the call's run list (`PASS_MAX_RUNS` runs of the thread's, lent for the call), its first `runs` set.
    unsafe { core::slice::from_raw_parts_mut(call.runs, runs as usize) }
}

/// The index of the run that holds guest byte `at`.
fn run_of(call: &PassCall, runs: u32, at: u64) -> usize {
    list(call, runs).iter().position(|r| r.at <= at && at < r.at + u64::from(r.n)).expect("a run over the byte")
}

/// A byte of the call's store that no run of its list uses.
fn spare(call: &PassCall, runs: u32) -> *mut u8 {
    let used = |p: *const u8| list(call, runs).iter().any(|r| r.bytes <= p && p < r.bytes.wrapping_add(r.n as usize));
    // SAFETY: inside the call's store.
    (0..PASS_STORE_BYTES).rev().map(|o| unsafe { call.store.add(o) }).find(|&p| !used(p)).expect("a free byte")
}

/// A pass kernel with a planted fault: the real one, then the selected group written wrong.
fn broken_value(call: &PassCall, runs: &mut u32, why: &mut c_int) -> c_int {
    let done = pass::real_kernel(call, runs, why);
    let r = list(call, *runs)[run_of(call, *runs, STATE + 244)];
    // SAFETY: the run's byte for the selected group, in the call's store.
    unsafe { *r.bytes.cast_mut().add((STATE + 244 - r.at) as usize) = 7 };
    done
}

/// A pass kernel with a planted fault: the real one, then a byte the pass never writes listed (its value kept).
fn broken_extra(call: &PassCall, runs: &mut u32, why: &mut c_int) -> c_int {
    let done = pass::real_kernel(call, runs, why);
    let byte = spare(call, *runs);
    // SAFETY: a free byte of the call's store; the list has room past its `runs`.
    unsafe {
        *byte = 0xcc;
        *call.runs.add(*runs as usize) = PassRun { at: OUT + 4, bytes: byte, n: 1 };
    }
    *runs += 1;
    done
}

/// A pass kernel with a planted fault: the real one, then the run over the output bone's body dropped.
fn broken_dropped(call: &PassCall, runs: &mut u32, why: &mut c_int) -> c_int {
    let done = pass::real_kernel(call, runs, why);
    let i = run_of(call, *runs, OUT + 16);
    list(call, *runs).swap(i, *runs as usize - 1);
    *runs -= 1;
    done
}

#[test]
fn check_mode_compares_every_write_and_catches_planted_faults() {
    let _g = test_start_pass(Mode::On);
    if !ffi::kernels_fma() {
        return;
    }
    // the bytes the pass leaves, from the plain path
    let mut c = call(7);
    assert_eq!(run(&mut c), 1);
    let after = vec![(HEAP, fake::read(HEAP, 0x2000)), (TOP, fake::read(TOP, 0x1000))];
    crate::PASS_MODE.store(Mode::Check as u8, Relaxed);
    lifted(after);
    let mut c = call(7);
    assert_eq!(run(&mut c), 1, "check mode: the hook ran the lifted pass");
    assert_eq!((stats::total(Piece::Pass, S::Checked), stats::total(Piece::Pass, S::Mismatch)), (1, 0));
    for (k, broken) in [broken_value as pass::Kernel, broken_extra, broken_dropped].into_iter().enumerate() {
        pass::KERNEL.set(broken);
        let mut c = call(7);
        assert_eq!(run(&mut c), 1);
        assert_eq!(stats::total(Piece::Pass, S::Mismatch), k as i64 + 1, "planted fault {k}");
    }
    let lines: Vec<String> = fake::log_lines().into_iter().map(|(_, l)| l).collect();
    assert!(
        lines.iter().any(|l| l.contains("MISMATCH (the first) in model pass f_802c7420: the selected group byte 0")),
        "{lines:?}"
    );
    // the close: the pass's own line and its declines line, the leaf pieces' none (their switch off)
    crate::end();
    let lines: Vec<String> = fake::log_lines().into_iter().map(|(_, l)| l).collect();
    let all = lines.join("\n");
    assert!(
        all.contains(
            "animation pass (HOS_NATIVE_ANIMATION_PASS=check) model pass f_802c7420: calls 5, native 5, lifted 0, \
             compared 4, not compared 0, MISMATCHES 3; MISMATCHES in all 3"
        ),
        "{all}"
    );
    assert!(lines.iter().any(|l| l.starts_with("animation declines model pass f_802c7420: calls 5")), "{all}");
    assert!(!all.contains("animation (HOS_NATIVE_ANIMATION"), "{all}");
}

thread_local! {
    /// Which list [`broken_list`] hands back.
    static LIST_FAULT: core::cell::Cell<u8> = const { core::cell::Cell::new(0) };
}

/// A pass kernel whose list the hook must refuse: the real one's, then one run more that cannot be published (or a
/// count past the list's room).
fn broken_list(call: &PassCall, runs: &mut u32, why: &mut c_int) -> c_int {
    let done = pass::real_kernel(call, runs, why);
    let byte = spare(call, *runs);
    let bad = match LIST_FAULT.get() {
        // its bytes outside the store (one before it; then its last byte one past it)
        0 => PassRun { at: OUT + 4, bytes: call.store.wrapping_sub(1), n: 1 },
        1 => PassRun { at: OUT + 4, bytes: call.store.wrapping_add(PASS_STORE_BYTES - 1), n: 2 },
        // no byte
        2 => PassRun { at: OUT + 4, bytes: byte, n: 0 },
        // in the routine's stack frames; outside the window; wrapping
        3 => PassRun { at: SP - 8, bytes: byte, n: 1 },
        4 => PassRun { at: HEAP + 0x80_0000, bytes: byte, n: 1 },
        5 => PassRun { at: u64::MAX, bytes: byte, n: 2 },
        // in the game's image
        6 => PassRun { at: IMAGE.0 + 0x10, bytes: byte, n: 1 },
        // more runs than the list holds
        _ => {
            *runs = PASS_MAX_RUNS as u32 + 1;
            return done;
        }
    };
    // SAFETY: the list has room past its `runs`.
    unsafe { *call.runs.add(*runs as usize) = bad };
    *runs += 1;
    done
}

#[test]
fn a_list_with_a_run_it_cannot_publish_is_refused_whole() {
    let _g = test_start_pass(Mode::On);
    if !ffi::kernels_fma() {
        return;
    }
    // (a mapped page inside the routine's stack frames, for the run there)
    model();
    fake::map(SP - 0x1000, 0x1000);
    pass::KERNEL.set(broken_list);
    for k in 0..8 {
        LIST_FAULT.set(k);
        pass::forget_declined();
        let mut c = call(7);
        let (heap, top, x) = (fake::read(HEAP, 0x2000), fake::read(TOP, 0x1000), c.x);
        assert_eq!(run(&mut c), 0, "list {k}");
        assert_eq!(
            (fake::read(HEAP, 0x2000), fake::read(TOP, 0x1000), c.x),
            (heap, top, x),
            "list {k}: nothing stored"
        );
        assert!(fake::marks().is_empty() && pass::last_writes().is_empty(), "list {k}");
        assert_eq!(stats::total_why(Piece::Pass, Reason::Output), i64::from(k) + 1, "list {k}");
    }
    // a refused list stays with the model: its next seven calls run lifted without the kernel
    let mut c = call(7);
    assert_eq!(run(&mut c), 0);
    assert_eq!(stats::total_why(Piece::Pass, Reason::Again), 1);
    // the real kernel again: answered
    pass::KERNEL.set(pass::real_kernel);
    pass::forget_declined();
    let mut c = call(7);
    assert_eq!(run(&mut c), 1);
}
