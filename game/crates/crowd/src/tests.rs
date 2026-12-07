//! The hooks on the stand-in host, game-free: which callbacks the switch installs, what each hook writes and hands back
//! against its kernel run on the same bytes, the declines and their reasons, check mode's compare (and a planted fault
//! it must catch), `HOS_AB`, and the counts' lines. The data are made up (the solver's constants at the values the
//! spec names as their usual ones); guest memory sits at 64 GB and just below the window's top (2^39), as the game's
//! heap and stacks do. The kernels' exactness against the game's routines is held offline, in an Arm emulator: it needs
//! the game.

use core::ffi::c_int;
use core::mem::MaybeUninit;
use core::sync::atomic::Ordering::Relaxed;

use game_sites::{Handler, SiteId};
use host_sys::Ctx;
use host_sys::fake;

use crate::ffi::{self, Out};
use crate::layout::{AGENT_FN, CAPSULE_FN, CONST_OFFSET_ROW, CONST_STEP_ROW, CONSTANTS_CELL};
use crate::stats::{self, Piece, Reason, S};
use crate::{Mode, choose, test_start, whole};

/// The heap's start (64 GB): the data.
const HEAP: u64 = 1 << 36;
/// Just below the window's top (2^39): the stack.
const TOP: u64 = (1 << 39) - 0x1_0000;
const SP: u64 = TOP + 0x8000;
/// Where the constant table is (made up), the cell pointing at it.
const CONSTS: u64 = HEAP + 0x8000;

const POS: u64 = HEAP;
const BLOCK: u64 = HEAP + 0x100;
const TABLE: u64 = HEAP + 0x1000;
const PEN: u64 = HEAP + 0x1400;
const BYTES: u64 = HEAP + 0x2000;
const ACC: u64 = HEAP + 0x3000;
const CELLS: u64 = HEAP + 0x3100;
const AGENTS: u64 = HEAP + 0x4000;

/// A worker thread's own stand-in host: the build, and no patch (the pieces' answers are shared, the hosts not).
fn worker_host() {
    fake::set_build("test", crate::layout::BUILD);
    host_sys::info::set_exefs_writes(Some(vec![]));
}

/// The unwired pieces' hooks (slower than the lift: no site, no callback), run by name here alone.
const UNWIRED: [(&str, game_sites::SiteFn); 2] =
    [("crowd.capsule", whole::on_capsule), ("crowd.agent", whole::on_agent)];

/// The site's callback run on `c`, as the hook would (an unwired piece's hook as an installed one would run).
fn run(site: &str, c: &mut Ctx) -> i32 {
    let f = UNWIRED.iter().find(|(s, _)| *s == site).map(|&(_, f)| f).unwrap_or_else(|| {
        crate::callbacks().into_iter().find(|(s, _)| *s == site).unwrap_or_else(|| panic!("{site}: no callback")).1
    });
    // (the hooks use the context alone: an unwired piece, which has no site, runs at the choice loop's)
    let id = SiteId::by_name(site).unwrap_or_else(|| SiteId::by_name("crowd.choose").expect("a site of the table"));
    Handler::Fn(f).run_for_test(id, c)
}

fn f32s(v: &[f32]) -> Vec<u8> {
    v.iter().flat_map(|f| f.to_le_bytes()).collect()
}

fn q(l: [f32; 4]) -> [u64; 2] {
    let b = l.map(f32::to_bits);
    [native_hook::regs::lo64(b[0], b[1]), native_hook::regs::lo64(b[2], b[3])]
}

/// The memory every piece reads: the data, the stack, the constants (OFFSET -1, ONES 1, STEP 1/127, NEVER, a
/// PENALTY pair), the two fixed rows, the candidates' bytes.
fn world() {
    if host_sys::mem::range(HEAP, 1).is_none() {
        fake::map(HEAP, 0x1_0000);
        fake::map(TOP, 0x1_0000);
        fake::map(CONSTANTS_CELL & !0xfff, 0x1000);
        fake::map(CONST_OFFSET_ROW & !0xfff, 0x1000);
    }
    fake::write_u64(CONSTANTS_CELL, CONSTS);
    let step = 1.0f32 / 127.0;
    fake::write(CONSTS + 0x40, &f32s(&[-1.0; 4]));
    fake::write(CONSTS + 0x60, &f32s(&[1.0; 4]));
    fake::write(CONSTS + 0x1e0, &f32s(&[step, step]));
    fake::write(CONSTS + 0x250, &f32s(&[3.0e38; 4]));
    fake::write(CONSTS + 0x2a0, &f32s(&[2.0, 2.0]));
    fake::write(CONST_OFFSET_ROW, &f32s(&[-1.0; 4]));
    fake::write(CONST_STEP_ROW, &f32s(&[step, step]));
    let bytes: Vec<u8> = (0..264u32).map(|i| (i * 37 % 256) as u8).collect();
    fake::write(BYTES, &bytes);
    fake::write(TABLE, &f32s(&[100.0; 128]));
    fake::write(PEN, &f32s(&[0.5; 128]));
    fake::write(ACC, &f32s(&[0.25, -0.5, 1.0, 0.0]));
}

/// The candidate block: the bytes' base, the plane's two axes (x and z), group 0's candidates, the time pair.
fn block() {
    fake::write_u64(BLOCK, BYTES);
    fake::write(BLOCK + 0x10, &f32s(&[1.0, 0.0, 0.0, 0.0, 0.0, 0.0, 1.0, 0.0]));
    fake::write(BLOCK + 0x30, &f32s(&[-0.5, 0.0, 0.5, 1.0, 0.25, -0.25, 0.75, -1.0]));
    fake::write(BLOCK + 0x50, &f32s(&[1.0, 1.0]));
}

/// A capsule from (0,0,0) to (4,0,0), radius 0.5, the character at (2, 0, z); the context at the routine's entry.
fn capsule(z: f32) -> Ctx {
    world();
    block();
    fake::write(POS, &f32s(&[2.0, 0.0, z, 0.0]));
    fake::write(POS + 0x10, &f32s(&[0.0; 4]));
    fake::write(POS + 0x20, &f32s(&[4.0, 0.0, 0.0, 0.0]));
    fake::write(POS + 0x30, &f32s(&[0.5, 0.5]));
    fake::write(POS + 0x40, &f32s(&[0.75, 0.75]));
    fake::write_u64(CELLS, TABLE);
    fake::write_u64(SP, ACC);
    let mut c = Ctx::zeroed();
    (c.x[0], c.x[1], c.x[2], c.x[3], c.x[4], c.x[5], c.x[6], c.x[31]) =
        (POS, POS + 0x10, POS + 0x20, POS + 0x30, POS + 0x40, BLOCK, CELLS, SP);
    for r in 19..29 {
        c.x[r] = 0x1900 + r as u64;
    }
    c.vreg[8] = [0x8888, 0x8989];
    c
}

/// Two characters at (0,0,0) and (`bx`,0,0), radius 0.5 each; the first moving along x; the plane's normal y.
fn agents(bx: f32) -> Ctx {
    world();
    block();
    let (a, b, n, g, k) = (AGENTS, AGENTS + 0x100, AGENTS + 0x200, AGENTS + 0x210, AGENTS + 0x218);
    for (at, x, vx) in [(a, 0.0, 1.0), (b, bx, 0.0)] {
        fake::write(at + 0x30, &f32s(&[x, 0.0, 0.0, 0.0, vx, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0]));
        fake::write(at + 0xa0, &f32s(&[0.5]));
        fake::write(at + 0xd8, &f32s(&[0.5]));
        fake::write_u32(at + 0xdc, 0);
    }
    fake::write(n, &f32s(&[0.0, 1.0, 0.0, 0.0]));
    fake::write(g, &f32s(&[1.0, 1.0]));
    fake::write(k, &f32s(&[0.75, 0.75]));
    fake::write_u64(CELLS, TABLE);
    fake::write_u64(CELLS + 8, PEN);
    fake::write_u64(SP, ACC);
    let mut c = Ctx::zeroed();
    (c.x[0], c.x[1], c.x[2], c.x[3], c.x[4], c.x[5], c.x[6], c.x[7], c.x[31]) =
        (a, b, n, BLOCK, g, k, CELLS, CELLS + 8, SP);
    c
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

/// A whole function's kernel on the stand-in's bytes: its answer (`None`: declined).
fn kernel(k: whole::Kernel, c: &Ctx) -> Option<Box<Out>> {
    let mut o = Box::new(MaybeUninit::<Out>::zeroed());
    let mut why: c_int = 0;
    let done = k(&c.x, 0, o.as_mut_ptr(), &mut why);
    // SAFETY: zeroed, then written by the kernel: every byte initialised.
    (done != 0).then(|| unsafe { Box::from_raw(Box::into_raw(o).cast::<Out>()) })
}

#[test]
fn the_switch_decides_the_callbacks() {
    let _g = test_start(Mode::Off);
    assert!(crate::callbacks().is_empty(), "HOS_NATIVE_CROWD=0: no hook");
    crate::MODE.store(Mode::On as u8, Relaxed);
    let on: Vec<&str> = crate::callbacks().iter().map(|(s, _)| *s).collect();
    assert_eq!(on, ["crowd.choose"], "the way out only in check mode");
    crate::MODE.store(Mode::Check as u8, Relaxed);
    let mut check: Vec<&str> = crate::callbacks().iter().map(|(s, _)| *s).collect();
    // every crowd site of the table has its callback, and every callback names a site of the table
    let mut table: Vec<&str> = SiteId::all().map(SiteId::name).filter(|n| n.starts_with("crowd.")).collect();
    table.sort_unstable();
    check.sort_unstable();
    assert_eq!(table, check);
    assert_eq!(crate::END_MISSING.load(Relaxed), 0);
}

#[test]
fn the_slower_pieces_are_not_installed() {
    // capsule and agent: slower than main's lift, left unwired: no site in the table, no callback in any mode
    for m in [Mode::Off, Mode::On, Mode::Check] {
        let _g = test_start(m);
        let installed = crate::callbacks();
        for (site, _) in UNWIRED {
            assert!(SiteId::by_name(site).is_none(), "{site}: no site");
            assert!(!installed.iter().any(|(s, _)| *s == site), "{m:?} {site}: no callback");
            assert!(!crate::ENGINE.iter().any(|(s, _)| *s == site), "{site}: not an engine hook");
        }
    }
}

#[test]
fn the_mode_is_read_by_the_switches_rule() {
    let _g = test_start(Mode::On);
    for (v, m) in [("0", Mode::Off), ("off", Mode::Off), ("No", Mode::Off), ("", Mode::Off), ("1", Mode::On)] {
        fake::set_switch("HOS_NATIVE_CROWD", v);
        assert_eq!(crate::read_mode(), m, "{v:?}");
    }
    for v in ["check", "Check"] {
        fake::set_switch("HOS_NATIVE_CROWD", v);
        assert_eq!(crate::read_mode(), Mode::Check);
    }
}

#[test]
fn a_capsule_call_stores_the_kernels_bytes_and_returns() {
    let _g = test_start(Mode::On);
    // inside the capsule beside the segment: the accumulator and the score table written, 1 returned
    let mut c = capsule(0.2);
    let want = kernel(whole::Kernels::REAL.capsule, &c).expect("the kernel does this call");
    assert_eq!((want.acc_written, want.table_written, want.result), (1, 1, 1));
    let entry = snap(&c);
    assert_eq!(run("crowd.capsule", &mut c), 1, "done: the routine returns at once");
    assert_eq!(fake::read(ACC, 16), want.acc);
    assert_eq!(fake::read(TABLE, 512), want.table);
    assert_eq!(c.x[0], 1);
    assert_eq!(fake::marks(), vec![(ACC, 16), (TABLE, 512)], "stored in the routine's order, each marked");
    // nothing else handed back: the other registers, the flags and FPSR as they were
    assert_eq!((&c.x[1..], c.vreg, c.fpsr, c.n, c.z), (&entry.x[1..], entry.vreg, entry.fpsr, entry.n, entry.z));
    // outside it, a round capsule: the score table alone, 0 returned
    let mut c = capsule(3.0);
    let want = kernel(whole::Kernels::REAL.capsule, &c).expect("the kernel does this call");
    assert_eq!((want.acc_written, want.table_written, want.result), (0, 1, 0));
    assert_eq!(run("crowd.capsule", &mut c), 1);
    assert_eq!(fake::read(TABLE, 512), want.table);
    assert_eq!(c.x[0], 0, "the return value, the position's pointer before");
    stats::flush_now();
    assert_eq!((stats::total(Piece::Capsule, S::Calls), stats::total(Piece::Capsule, S::Native)), (2, 2));
}

#[test]
fn a_capsule_call_declined_writes_nothing() {
    let _g = test_start(Mode::On);
    let mut c = capsule(0.2);
    let table = fake::read(TABLE, 512);
    c.fpcr = 1 << 22; // (round towards plus infinity)
    assert_eq!(run("crowd.capsule", &mut c), 0, "the gate: lifted");
    c.fpcr = 1 << 24; // (FZ alone: open)
    fake::write(POS + 0x20, &f32s(&[0.0; 4])); // (a zero-length capsule)
    assert_eq!(run("crowd.capsule", &mut c), 0, "the kernel declines it");
    fake::write(POS + 0x20, &f32s(&[4.0, 0.0, 0.0, 0.0])); // (the capsule again, ...)
    c.x[6] = 0x7000_0000; // (... with no score table cell there)
    assert_eq!(run("crowd.capsule", &mut c), 0);
    assert_eq!((fake::read(TABLE, 512), fake::read(ACC, 16)), (table, f32s(&[0.25, -0.5, 1.0, 0.0])));
    assert!(fake::marks().is_empty());
    assert_eq!(c.x[0], POS);
    stats::flush_now();
    assert_eq!(stats::total(Piece::Capsule, S::Lifted), 3);
    assert_eq!(stats::total_why(Piece::Capsule, Reason::Gate), 1);
    assert_eq!(stats::total_why(Piece::Capsule, Reason::Kernel(4)), 1, "a zero-length capsule");
    assert_eq!(stats::total_why(Piece::Capsule, Reason::Kernel(1)), 1, "a range not mapped");
}

#[test]
fn a_guest_address_below_hook_reads_floor_is_declined() {
    let _g = test_start(Mode::On);
    // the score table's cell holding a low address, memory mapped there (as hook_read, the kernels refuse it: the
    // lifted code takes the fault as the game's own)
    let mut c = capsule(0.2);
    let low = 0x8_0000;
    fake::map(low, 0x1000);
    fake::write(low, &f32s(&[100.0; 128]));
    fake::write_u64(CELLS, low);
    let (table, acc) = (fake::read(low, 512), fake::read(ACC, 16));
    assert_eq!(run("crowd.capsule", &mut c), 0, "declined: the lifted routine runs");
    assert_eq!((fake::read(low, 512), fake::read(ACC, 16)), (table, acc), "nothing stored");
    assert!(fake::marks().is_empty());
    assert_eq!(c.x[0], POS);
    stats::flush_now();
    let refused =
        stats::total_why(Piece::Capsule, Reason::Kernel(1)) + stats::total_why(Piece::Capsule, Reason::Kernel(2));
    assert_eq!((stats::total(Piece::Capsule, S::Lifted), refused), (1, 1), "the read or the store resolver refused it");
}

#[test]
fn a_neighbour_call_stores_its_tables_in_order() {
    let _g = test_start(Mode::On);
    // apart: the penalty table and the score table, 0 returned
    let mut c = agents(5.0);
    let want = kernel(whole::Kernels::REAL.agent, &c).expect("the kernel does this call");
    assert_eq!((want.acc_written, want.pen_written, want.table_written, want.result), (0, 1, 1, 0));
    let vregs = c.vreg;
    assert_eq!(run("crowd.agent", &mut c), 1);
    assert_eq!((fake::read(PEN, 512), fake::read(TABLE, 512)), (want.pen.to_vec(), want.table.to_vec()));
    assert_eq!(fake::marks(), vec![(PEN, 512), (TABLE, 512)]);
    assert_eq!(c.vreg, vregs, "no vector register handed back");
    // overlapping: the accumulator and the score table, 1 returned
    let mut c = agents(0.5);
    let want = kernel(whole::Kernels::REAL.agent, &c).expect("the kernel does this call");
    assert_eq!((want.acc_written, want.pen_written, want.table_written, want.result), (1, 0, 1, 1));
    assert_eq!(run("crowd.agent", &mut c), 1);
    assert_eq!((fake::read(ACC, 16), fake::read(TABLE, 512)), (want.acc.to_vec(), want.table.to_vec()));
    assert_eq!(c.x[0], 1);
    // a neighbour of weight 0: nothing to avoid, 0 returned, nothing written
    let mut c = agents(5.0);
    fake::write(AGENTS + 0x100 + 0xd8, &f32s(&[0.0]));
    let before = fake::marks().len();
    assert_eq!(run("crowd.agent", &mut c), 1);
    assert_eq!((c.x[0], fake::marks().len()), (0, before));
}

/// The choice loop's state at its site: the frame words, the monitor's cell (a monitor with no stream), the two
/// tables, and the vector state of the set-up.
fn choice() -> Ctx {
    world();
    let (frame, cell, monitor) = (TOP + 0x4000, HEAP + 0x6000, HEAP + 0x7000);
    fake::write_u64(frame - 0xb0, BYTES);
    fake::write(frame - 0x38, &f32s(&[0.3, -0.2]));
    fake::write(frame - 0xb8, &f32s(&[0.1, 0.6]));
    fake::write(frame - 0x60, &f32s(&[1.5, 1.25]));
    fake::write_u64(cell, monitor);
    fake::write_u64(monitor + 0x3e8, 0);
    let times: Vec<f32> = (0..128).map(|i| if i % 3 == 0 { 3.0e38 } else { 0.5 + i as f32 / 16.0 }).collect();
    fake::write(TABLE, &f32s(&times));
    let mut c = Ctx::zeroed();
    (c.x[24], c.x[25], c.x[27], c.x[29], c.x[31]) = (TABLE, PEN, cell, frame, frame - 0x300);
    let step = 1.0f32 / 127.0;
    for (r, l) in [
        (4, [0.1; 4]),
        (5, [0.2, 0.3, 0.4, 0.5]),
        (6, [-0.1, 0.2, -0.3, 0.4]),
        (7, [2.0; 4]),
        (10, [0.25, -0.25, 0.75, -1.0]),
        (11, [-0.5, 0.0, 0.5, 1.0]),
        (16, [0.75; 4]),
        (17, [0.05; 4]),
        (18, [0.3; 4]),
        (19, [0.6; 4]),
        (20, [step; 4]),
        (21, [-1.0e30; 4]),
        (22, [0.4; 4]),
        (23, [1.0; 4]),
        (24, [1.1; 4]),
        (25, [-0.4; 4]),
        (26, [0.8; 4]),
        (29, [-1.0; 4]),
    ] {
        c.vreg[r] = q(l);
    }
    c.vreg[8] = [native_hook::regs::lo64(0, 1), native_hook::regs::lo64(2, 3)];
    c.vreg[30] = [native_hook::regs::lo64(4, 4), native_hook::regs::lo64(4, 4)];
    c.vreg[27] = [u64::MAX, u64::MAX];
    c.vreg[28] = [0, 0];
    c
}

/// The choice loop's answer, as the registers it hands back.
struct LoopWant {
    v: [[u64; 2]; 32],
}

/// The choice loop's kernel on the stand-in's bytes, its call bound from the context as the hook binds it.
fn loop_kernel(c: &Ctx) -> Option<LoopWant> {
    let call = choose::call_of(&c.x, &c.vreg, 0).ok()?;
    let mut o = ffi::ChooseOut::default();
    let mut why: c_int = 0;
    (choose::real_kernel(&call, &mut o, &mut why) != 0).then(|| {
        let mut v = [[0; 2]; 32];
        v[21] = q_bits(o.best);
        v[28] = q_bits(o.best_index);
        LoopWant { v }
    })
}

fn q_bits(l: [u32; 4]) -> [u64; 2] {
    [native_hook::regs::lo64(l[0], l[1]), native_hook::regs::lo64(l[2], l[3])]
}

#[test]
fn the_choice_loop_hands_back_the_best_scores_and_their_indices() {
    let _g = test_start(Mode::On);
    let mut c = choice();
    let want = loop_kernel(&c).expect("the kernel does this loop");
    assert_ne!(want.v[21], c.vreg[21], "the best scores moved");
    let entry = snap(&c);
    assert_eq!(run("crowd.choose", &mut c), 1, "done: the jump to the way out");
    assert_eq!((c.vreg[21], c.vreg[28]), (want.v[21], want.v[28]));
    for r in (0..32).filter(|&r| r != 21 && r != 28) {
        assert_eq!(c.vreg[r], entry.vreg[r], "v{r}: not read after the loop, not handed back");
    }
    assert_eq!((c.x, c.fpsr), (entry.x, entry.fpsr));
    assert!(fake::marks().is_empty(), "the loop writes no memory");
    // declined: the unpack's zero register not zero, a frame word outside the window, the monitor not made yet, a
    // NaN read
    for (what, why) in
        [("zero", Reason::Zero), ("frame", Reason::Frame), ("monitor", Reason::Kernel(8)), ("nan", Reason::Kernel(5))]
    {
        let mut c = choice();
        match what {
            "zero" => c.vreg[31] = [0, 1],
            "frame" => c.x[29] = 0x7000_0000,
            "monitor" => fake::write_u64(HEAP + 0x6000, 0),
            _ => c.vreg[17] = q([f32::NAN; 4]),
        }
        let entry = snap(&c);
        assert_eq!(run("crowd.choose", &mut c), 0, "{what}");
        assert_eq!((c.x, c.vreg), (entry.x, entry.vreg), "{what}: nothing handed back");
        assert_eq!(stats::total_why(Piece::Choose, why), 1, "{what}");
    }
}

#[test]
fn hos_ab_runs_the_switchs_off_side_lifted() {
    let _g = test_start(Mode::On);
    let mut l = choice();
    let mut c = capsule(0.2);
    let table = fake::read(TABLE, 512);
    fake::set_ab("HOS_NATIVE_CROWD", Some(0));
    assert_eq!(run("crowd.capsule", &mut c), 0);
    let v21 = l.vreg[21];
    assert_eq!(run("crowd.choose", &mut l), 0);
    assert_eq!((fake::read(TABLE, 512), l.vreg[21]), (table, v21), "nothing written");
    fake::set_ab("HOS_NATIVE_CROWD", None);
    assert_eq!(run("crowd.capsule", &mut c), 1);
    stats::flush_now();
    assert_eq!(stats::total_why(Piece::Capsule, Reason::Ab), 1);
    assert_eq!(stats::total_why(Piece::Choose, Reason::Ab), 1);
}

/// A capsule kernel with a planted fault: the real one, then one bit of its score table's last group flipped.
fn broken_capsule(x: &[u64; 32], fz: c_int, o: *mut Out, why: &mut c_int) -> c_int {
    let done = whole::capsule_kernel(x, fz, o, why);
    // SAFETY: the answer the kernel just filled.
    unsafe {
        if done != 0 && (*o).table_written != 0 {
            (*o).table[500] ^= 1;
        }
    }
    done
}

/// The lifted capsule routine in the stand-in: as exact as the kernel (it stores the kernel's bytes, `want`, where the
/// kernel writes, and returns its value).
fn lifted_capsule(want: &Out) {
    let (acc, table, result) = (want.acc, want.table, u64::from(want.result));
    let (acc_written, table_written) = (want.acc_written != 0, want.table_written != 0);
    fake::add_function(CAPSULE_FN, move |_| {
        if acc_written {
            fake::write(ACC, &acc);
        }
        if table_written {
            fake::write(TABLE, &table);
        }
        host_sys::call::CallResult { x0: result, s0: 0.0, s1: 0.0 }
    });
}

#[test]
fn check_mode_compares_every_write_and_catches_a_planted_fault() {
    let _g = test_start(Mode::Check);
    let mut c = capsule(0.2);
    let entry_bytes = fake::read(TABLE, 512);
    let want = kernel(whole::Kernels::REAL.capsule, &c).expect("the kernel does this call");
    lifted_capsule(&want);
    assert_eq!(run("crowd.capsule", &mut c), 1, "check mode: the hook ran the lifted routine");
    stats::flush_now();
    assert_eq!((stats::total(Piece::Capsule, S::Checked), stats::total(Piece::Capsule, S::Mismatch)), (1, 0));
    // the planted fault: the kernel's answer one bit off from the lifted routine's
    fake::write(TABLE, &entry_bytes);
    whole::KERNELS.set(whole::Kernels { capsule: broken_capsule, agent: whole::Kernels::REAL.agent });
    let mut c = capsule(0.2);
    assert_eq!(run("crowd.capsule", &mut c), 1);
    stats::flush_now();
    assert_eq!((stats::total(Piece::Capsule, S::Checked), stats::total(Piece::Capsule, S::Mismatch)), (2, 1));
    let lines = fake::log_lines();
    assert!(
        lines.iter().any(|(_, l)| l.contains("MISMATCH (the first) in capsule f_820e2520")
            && l.contains("the score table, group 31 byte 4")),
        "{lines:?}"
    );
    // a lifted routine that returns another value: a mismatch (the callee-saved registers' and FPSR's compare is
    // native_hook::check::seen_diff's, held by its own tests)
    whole::KERNELS.set(whole::Kernels::REAL);
    let mut c = capsule(0.2);
    let (acc, table) = (want.acc, want.table);
    fake::add_function(CAPSULE_FN, move |_| {
        fake::write(ACC, &acc);
        fake::write(TABLE, &table);
        host_sys::call::CallResult { x0: 3, s0: 0.0, s1: 0.0 }
    });
    fake::write(TABLE, &entry_bytes);
    assert_eq!(run("crowd.capsule", &mut c), 1);
    stats::flush_now();
    assert_eq!((stats::total(Piece::Capsule, S::Checked), stats::total(Piece::Capsule, S::Mismatch)), (3, 2));
    // a declined call is not compared: the lifted routine runs on its own
    let mut c = capsule(0.2);
    c.fpcr = 1 << 22;
    assert_eq!(run("crowd.capsule", &mut c), 0);
    // no lifted routine to run from the hook: not compared
    fake::reset();
    let mut c = capsule(0.2);
    assert_eq!(run("crowd.capsule", &mut c), 0);
    stats::flush_now();
    assert_eq!(stats::total(Piece::Capsule, S::Unchecked), 1);
}

#[test]
fn check_mode_compares_the_loops_hand_back_at_its_way_out() {
    let _g = test_start(Mode::Check);
    let mut c = choice();
    let want = loop_kernel(&c).expect("the kernel does this loop");
    assert_eq!(run("crowd.choose", &mut c), 0, "check mode: the lifted loop runs");
    // (the lifted loop, as exact: the kernel's v21 and v28; the rest of its registers are not read after it)
    (c.vreg[21], c.vreg[28], c.vreg[3], c.x[26]) = (want.v[21], want.v[28], [7, 7], 32);
    assert_eq!(run("crowd.chooseEnd", &mut c), 0);
    stats::flush_now();
    assert_eq!((stats::total(Piece::Choose, S::Checked), stats::total(Piece::Choose, S::Mismatch)), (1, 0));
    // a lifted loop whose best index differs in one lane: a mismatch
    let mut c = choice();
    assert_eq!(run("crowd.choose", &mut c), 0);
    (c.vreg[21], c.vreg[28]) = (want.v[21], [want.v[28][0] ^ (1 << 32), want.v[28][1]]);
    run("crowd.chooseEnd", &mut c);
    stats::flush_now();
    assert_eq!((stats::total(Piece::Choose, S::Checked), stats::total(Piece::Choose, S::Mismatch)), (2, 1));
    assert!(fake::log_lines().iter().any(|(_, l)| l.contains("MISMATCH (the first) in choose f_820e3140: v28")));
    // a way out with nothing pending compares nothing
    run("crowd.chooseEnd", &mut c);
    stats::flush_now();
    assert_eq!(stats::total(Piece::Choose, S::Checked), 2);
}

#[test]
fn the_close_logs_the_counts_and_a_declines_line_a_piece() {
    let _g = test_start(Mode::On);
    let mut c = capsule(0.2);
    assert_eq!(run("crowd.capsule", &mut c), 1);
    c.fpcr = 1 << 23;
    assert_eq!(run("crowd.capsule", &mut c), 0);
    fake::write(POS + 0x20, &f32s(&[0.0; 4]));
    (c.fpcr, c.x[0]) = (0, POS);
    assert_eq!(run("crowd.capsule", &mut c), 0);
    crate::end();
    let lines: Vec<String> = fake::log_lines().into_iter().map(|(_, l)| l).collect();
    let all = lines.join("\n");
    assert!(
        all.contains(
            "crowd (HOS_NATIVE_CROWD=1) capsule f_820e2520: calls 3, native 1, lifted 2; agent f_820e1d60: calls 0"
        ),
        "{all}"
    );
    assert!(
        lines
            .iter()
            .any(|l| l.starts_with("crowd declines capsule f_820e2520: calls 3 (declined 2), records 3, lifted 2")
                && l.contains("gate: FPCR call: calls 1")
                && l.contains("a zero-length capsule (kernel): calls 1")),
        "{all}"
    );
    assert!(lines.iter().any(|l| l.starts_with("crowd declines choose f_820e3140: calls 0")), "{all}");
    assert!(lines.iter().all(|l| l.len() < 1023));
}

#[test]
fn a_neighbour_call_declined_writes_nothing() {
    let _g = test_start(Mode::On);
    // apart, its penalty table over its score table: the kernel declines the overlap
    let mut c = agents(5.0);
    fake::write_u64(CELLS + 8, TABLE + 16);
    let (table, pen, acc) = (fake::read(TABLE, 512), fake::read(PEN, 512), fake::read(ACC, 16));
    let entry = snap(&c);
    assert_eq!(run("crowd.agent", &mut c), 0, "declined: the lifted routine runs");
    assert_eq!((fake::read(TABLE, 512), fake::read(PEN, 512), fake::read(ACC, 16)), (table, pen, acc));
    assert_eq!((c.x, c.vreg, c.fpsr), (entry.x, entry.vreg, entry.fpsr), "no register written");
    assert!(fake::marks().is_empty());
    assert_eq!(stats::total(Piece::Agent, S::Lifted), 1);
    assert_eq!(stats::total_why(Piece::Agent, Reason::Kernel(3)), 1, "tables that meet");
}

#[test]
fn an_output_inside_the_games_image_is_declined_before_any_store() {
    let _g = test_start(Mode::On);
    // inside the capsule: the accumulator (outside the image) then the score table, which crosses into the image
    let mut c = capsule(0.2);
    assert!(kernel(whole::Kernels::REAL.capsule, &c).is_some_and(|o| o.acc_written == 1 && o.table_written == 1));
    fake::set_main_image(host_sys::info::MainImage { base: TABLE + 0x100, size: 0x1000, code_end: TABLE + 0x200 });
    let (table, acc) = (fake::read(TABLE, 512), fake::read(ACC, 16));
    assert_eq!(run("crowd.capsule", &mut c), 0);
    assert_eq!((fake::read(TABLE, 512), fake::read(ACC, 16)), (table, acc), "not even the earlier, valid store");
    assert!(fake::marks().is_empty());
    assert_eq!(c.x[0], POS);
    assert_eq!(stats::total_why(Piece::Capsule, Reason::Kernel(2)), 1, "the store resolver refused it");
    // check mode declines it the same way
    crate::MODE.store(Mode::Check as u8, Relaxed);
    assert_eq!(run("crowd.capsule", &mut c), 0);
    assert_eq!(stats::total_why(Piece::Capsule, Reason::Kernel(2)), 2);
}

/// A neighbour kernel with a planted fault: the real one, but on the apart way it says it does not write the penalty
/// table (its bytes still computed).
fn broken_agent(x: &[u64; 32], fz: c_int, o: *mut Out, why: &mut c_int) -> c_int {
    let done = whole::agent_kernel(x, fz, o, why);
    // SAFETY: the answer the kernel just filled.
    unsafe {
        if done != 0 && (*o).result == 0 && (*o).pen_written != 0 {
            (*o).pen_written = 0;
        }
    }
    done
}

#[test]
fn check_mode_catches_a_store_the_kernel_leaves_out() {
    let _g = test_start(Mode::Check);
    let mut c = agents(5.0);
    let want = kernel(whole::Kernels::REAL.agent, &c).expect("the kernel does this call");
    let (pen, table) = (want.pen, want.table);
    // (the lifted routine, as exact: both tables)
    fake::add_function(AGENT_FN, move |_| {
        fake::write(PEN, &pen);
        fake::write(TABLE, &table);
        host_sys::call::CallResult::default()
    });
    whole::KERNELS.set(whole::Kernels { capsule: whole::Kernels::REAL.capsule, agent: broken_agent });
    assert_eq!(run("crowd.agent", &mut c), 1);
    assert_eq!((stats::total(Piece::Agent, S::Checked), stats::total(Piece::Agent, S::Mismatch)), (1, 1));
    let lines = fake::log_lines();
    assert!(
        lines.iter().any(|(_, l)| l.contains("MISMATCH (the first) in agent f_820e1d60: the penalty table, group")),
        "{lines:?}"
    );
    // the real kernel: no mismatch
    whole::KERNELS.set(whole::Kernels::REAL);
    let mut c = agents(5.0);
    assert_eq!(run("crowd.agent", &mut c), 1);
    assert_eq!((stats::total(Piece::Agent, S::Checked), stats::total(Piece::Agent, S::Mismatch)), (2, 1));
}

#[test]
fn check_mode_counts_every_loop_answer_compared_or_not() {
    let _g = test_start(Mode::Check);
    let want = loop_kernel(&choice()).expect("the kernel does this loop");
    // two entries without a way out between: the first answer is not compared
    let mut c = choice();
    assert_eq!(run("crowd.choose", &mut c), 0);
    let mut c = choice();
    assert_eq!(run("crowd.choose", &mut c), 0);
    (c.vreg[21], c.vreg[28]) = (want.v[21], want.v[28]);
    run("crowd.chooseEnd", &mut c);
    // a third left waiting at the close
    let mut c = choice();
    assert_eq!(run("crowd.choose", &mut c), 0);
    let s = |x| stats::total(Piece::Choose, x);
    assert_eq!((s(S::Native), s(S::Checked), s(S::Unchecked), s(S::Pending)), (3, 1, 1, 1));
    crate::end();
    let lines: Vec<String> = fake::log_lines().into_iter().map(|(_, l)| l).collect();
    assert!(
        lines.iter().any(|l| l.contains("choose f_820e3140: calls 3, native 3, lifted 0, compared 1, not compared 2")),
        "answered = compared + not compared at the close: {lines:?}"
    );
    // a build that places no way out: each answer is not compared at once, none waits
    choose::PENDING.set(None);
    stats::reset();
    fake::set_build("test", "0000000000000000000000000000000000000000");
    let mut c = choice();
    assert_eq!(run("crowd.choose", &mut c), 0);
    assert_eq!((s(S::Native), s(S::Unchecked), s(S::Pending)), (1, 1, 0));
    assert!(choose::PENDING.with_borrow(Option::is_none));
}

#[test]
fn check_mode_compares_what_lives_through_the_loop() {
    let _g = test_start(Mode::Check);
    let want = loop_kernel(&choice()).expect("the kernel does this loop");
    for r in [19, 29, 31] {
        let mut c = choice();
        c.x[19] = 0x1919;
        assert_eq!(run("crowd.choose", &mut c), 0);
        (c.vreg[21], c.vreg[28]) = (want.v[21], want.v[28]);
        c.x[r] ^= 8;
        let before = stats::total(Piece::Choose, S::Mismatch);
        run("crowd.chooseEnd", &mut c);
        assert_eq!(stats::total(Piece::Choose, S::Mismatch), before + 1, "x{r} changed through the loop");
    }
}

#[test]
fn a_workers_last_calls_reach_the_close() {
    let _g = test_start(Mode::On);
    // another thread, its own stand-in host: three calls (far fewer than a flush's 256), then it ends
    std::thread::spawn(|| {
        worker_host();
        let mut c = capsule(0.2);
        for _ in 0..3 {
            run("crowd.capsule", &mut c);
            c.x[0] = POS;
        }
    })
    .join()
    .expect("the worker");
    assert_eq!((stats::total(Piece::Capsule, S::Calls), stats::total(Piece::Capsule, S::Native)), (3, 3));
    crate::end();
    assert!(fake::log_lines().iter().any(|(_, l)| l.contains("capsule f_820e2520: calls 3, native 3, lifted 0")));
}

/// A loop kernel with a planted fault: the real one, then lane 2's best index one group off.
fn broken_loop(call: &ffi::ChooseCall, o: &mut ffi::ChooseOut, why: &mut c_int) -> c_int {
    let done = choose::real_kernel(call, o, why);
    o.best_index[2] = o.best_index[2].wrapping_add(4);
    done
}

#[test]
fn check_mode_catches_a_planted_fault_in_the_loops_kernel() {
    let _g = test_start(Mode::Check);
    let want = loop_kernel(&choice()).expect("the kernel does this loop");
    choose::KERNEL.set(broken_loop);
    let mut c = choice();
    assert_eq!(run("crowd.choose", &mut c), 0);
    // (the lifted loop, as exact as the real kernel)
    (c.vreg[21], c.vreg[28]) = (want.v[21], want.v[28]);
    run("crowd.chooseEnd", &mut c);
    assert_eq!((stats::total(Piece::Choose, S::Checked), stats::total(Piece::Choose, S::Mismatch)), (1, 1));
    assert!(fake::log_lines().iter().any(|(_, l)| l.contains("MISMATCH (the first) in choose f_820e3140: v28")));
}

#[test]
fn under_flush_to_zero_and_any_status_the_hooks_leave_fpsr_as_it_was() {
    let _g = test_start(Mode::On);
    for (fpcr, fpsr) in [(1u64 << 24, 0u64), (1 << 24, u64::from(crate::FPSR_IN)), (0, 0x10)] {
        let mut c = capsule(0.2);
        (c.fpcr, c.fpsr) = (fpcr, fpsr);
        assert_eq!(run("crowd.capsule", &mut c), 1, "FPCR {fpcr:#x}: FZ alone is open");
        assert_eq!(c.fpsr, fpsr);
        let mut c = agents(5.0);
        (c.fpcr, c.fpsr) = (fpcr, fpsr);
        assert_eq!(run("crowd.agent", &mut c), 1);
        assert_eq!(c.fpsr, fpsr);
        let mut c = choice();
        (c.fpcr, c.fpsr) = (fpcr, fpsr);
        assert_eq!(run("crowd.choose", &mut c), 1);
        assert_eq!(c.fpsr, fpsr);
    }
}

/// A capsule kernel double that answers as the real one but leaves every field it need not set holding garbage: an
/// address the hook must never read unless its region is flagged written.
fn garbage_capsule(x: &[u64; 32], fz: c_int, o: *mut Out, why: &mut c_int) -> c_int {
    let mut real = MaybeUninit::<Out>::zeroed();
    let done = whole::capsule_kernel(x, fz, real.as_mut_ptr(), why);
    // SAFETY: `o` is the hook's answer, `real` this function's; the garbage is written first, then only the fields
    // the interface says a done call sets.
    unsafe {
        core::ptr::write_bytes(o.cast::<u8>(), 0xa5, core::mem::size_of::<Out>());
        let r = real.assume_init_ref();
        (*o).result = r.result;
        (*o).acc_written = r.acc_written;
        (*o).pen_written = r.pen_written;
        (*o).table_written = r.table_written;
        if r.acc_written != 0 {
            (*o).acc_at = r.acc_at;
            (*o).acc = r.acc;
        }
        if r.table_written != 0 {
            (*o).table_at = r.table_at;
            (*o).table = r.table;
        }
    }
    done
}

#[test]
fn a_region_not_flagged_written_is_never_read() {
    let _g = test_start(Mode::On);
    whole::KERNELS.set(whole::Kernels { capsule: garbage_capsule, agent: whole::Kernels::REAL.agent });
    // outside the capsule: the score table alone; the accumulator's and the penalty table's addresses are garbage
    let mut c = capsule(3.0);
    let want = kernel(whole::Kernels::REAL.capsule, &c).expect("done");
    assert_eq!((want.acc_written, want.pen_written, want.table_written), (0, 0, 1));
    whole::ADDRESSES_READ.set(0);
    assert_eq!(run("crowd.capsule", &mut c), 1);
    assert_eq!(whole::ADDRESSES_READ.get(), 0b100, "the score table's address read, no other");
    assert_eq!(fake::read(TABLE, 512), want.table);
    assert_eq!(fake::marks(), vec![(TABLE, 512)], "only the flagged region stored and marked");
    // the time pair's first word zero: nothing written, every address garbage, none read
    let mut c = capsule(3.0);
    fake::write(BLOCK + 0x50, &f32s(&[0.0, 1.0]));
    whole::ADDRESSES_READ.set(0);
    assert_eq!(run("crowd.capsule", &mut c), 1);
    assert_eq!(whole::ADDRESSES_READ.get(), 0, "no address read");
    assert_eq!((c.x[0], fake::marks().len()), (0, 1));
    // and in check mode alike (the answer read once, before the destinations are copied)
    crate::MODE.store(Mode::Check as u8, Relaxed);
    let mut c = capsule(3.0);
    lifted_capsule(&want);
    whole::ADDRESSES_READ.set(0);
    assert_eq!(run("crowd.capsule", &mut c), 1);
    assert_eq!(whole::ADDRESSES_READ.get(), 0b100);
}

#[test]
fn check_mode_compares_a_way_out_that_writes_nothing_whatever_its_unused_destinations() {
    let _g = test_start(Mode::Check);
    // a neighbour of weight 0 (nothing to avoid, 0 returned), its unused cells pointing outside the window
    let mut c = agents(5.0);
    fake::write(AGENTS + 0x100 + 0xd8, &f32s(&[0.0]));
    fake::write_u64(CELLS, 0x7000_0000_0000);
    fake::write_u64(CELLS + 8, 0x7000_0000_0000);
    fake::write_u64(SP, 0x7000_0000_0000);
    // the lifted routine, wrong on purpose: it returns 1
    fake::add_function(AGENT_FN, |_| host_sys::call::CallResult { x0: 1, s0: 0.0, s1: 0.0 });
    assert_eq!(run("crowd.agent", &mut c), 1);
    let s = |x| stats::total(Piece::Agent, x);
    assert_eq!((s(S::Native), s(S::Checked), s(S::Unchecked), s(S::Mismatch)), (1, 1, 0, 1));
    assert!(fake::log_lines().iter().any(|(_, l)| l.contains("in agent f_820e1d60: x0 host 0x0 lifted 0x1")));
}

#[test]
fn check_mode_leaves_out_the_routines_dead_frame_in_a_destination_the_answer_does_not_write() {
    let _g = test_start(Mode::Check);
    // outside the capsule (the score table alone, 0 returned), its unused accumulator pointing into the routine's own
    // frame, where the lifted routine spills a scratch value: compared, no mismatch
    let mut c = capsule(3.0);
    let spill = SP - 0x40;
    fake::write_u64(SP, spill);
    let want = kernel(whole::Kernels::REAL.capsule, &c).expect("done");
    assert_eq!((want.acc_written, want.table_written, want.result), (0, 1, 0));
    let table = want.table;
    fake::add_function(CAPSULE_FN, move |_| {
        fake::write_u64(spill, 0x5555_5555_5555_5555);
        fake::write(TABLE, &table);
        host_sys::call::CallResult::default()
    });
    assert_eq!(run("crowd.capsule", &mut c), 1);
    // the neighbours apart (both tables, 0 returned), the unused stack argument pointing into the routine's frame
    let mut c = agents(5.0);
    let spill = SP - 0x10;
    fake::write_u64(SP, spill);
    let want = kernel(whole::Kernels::REAL.agent, &c).expect("done");
    assert_eq!((want.acc_written, want.pen_written, want.result), (0, 1, 0));
    let (pen, table) = (want.pen, want.table);
    fake::add_function(AGENT_FN, move |_| {
        fake::write_u64(spill, 0x5555_5555_5555_5555);
        fake::write(PEN, &pen);
        fake::write(TABLE, &table);
        host_sys::call::CallResult::default()
    });
    assert_eq!(run("crowd.agent", &mut c), 1);
    let (cap, agent) = (|x| stats::total(Piece::Capsule, x), |x| stats::total(Piece::Agent, x));
    assert_eq!((cap(S::Checked), cap(S::Mismatch), agent(S::Checked), agent(S::Mismatch)), (1, 0, 1, 0));
}

#[test]
fn check_mode_compares_every_destination_whatever_the_answer_writes() {
    let _g = test_start(Mode::Check);
    // outside the capsule (the score table alone, 0 returned): a lifted routine that also writes the accumulator
    let mut c = capsule(3.0);
    let want = kernel(whole::Kernels::REAL.capsule, &c).expect("done");
    assert_eq!((want.acc_written, want.table_written, want.result), (0, 1, 0));
    let table = want.table;
    fake::add_function(CAPSULE_FN, move |_| {
        fake::write(ACC, &f32s(&[9.0; 4]));
        fake::write(TABLE, &table);
        host_sys::call::CallResult::default()
    });
    assert_eq!(run("crowd.capsule", &mut c), 1);
    // the neighbours overlapping (the accumulator and the score table, 1 returned): one that also writes the penalties
    let mut c = agents(0.5);
    let want = kernel(whole::Kernels::REAL.agent, &c).expect("done");
    assert_eq!((want.acc_written, want.pen_written, want.table_written, want.result), (1, 0, 1, 1));
    let (acc, table) = (want.acc, want.table);
    fake::add_function(AGENT_FN, move |_| {
        fake::write(ACC, &acc);
        fake::write(PEN, &f32s(&[9.0; 128]));
        fake::write(TABLE, &table);
        host_sys::call::CallResult { x0: 1, s0: 0.0, s1: 0.0 }
    });
    assert_eq!(run("crowd.agent", &mut c), 1);
    // a neighbour of weight 0 (nothing written, 0 returned): one that writes the score table
    let mut c = agents(5.0);
    fake::write(AGENTS + 0x100 + 0xd8, &f32s(&[0.0]));
    fake::add_function(AGENT_FN, |_| {
        fake::write(TABLE, &f32s(&[9.0; 128]));
        host_sys::call::CallResult::default()
    });
    assert_eq!(run("crowd.agent", &mut c), 1);
    let (cap, agent) = (|x| stats::total(Piece::Capsule, x), |x| stats::total(Piece::Agent, x));
    assert_eq!((cap(S::Checked), cap(S::Mismatch), agent(S::Checked), agent(S::Mismatch)), (1, 1, 2, 2));
    // (the first mismatch's detail: the accumulator; each agent call differs from its kernel in one region alone)
    let lines = fake::log_lines();
    assert!(lines.iter().any(|(_, l)| l.contains("in capsule f_820e2520: the accumulator byte")), "{lines:?}");
}

#[test]
fn check_mode_compares_fpcr_at_the_loops_way_out() {
    let _g = test_start(Mode::Check);
    let want = loop_kernel(&choice()).expect("the kernel does this loop");
    let mut c = choice();
    assert_eq!(run("crowd.choose", &mut c), 0);
    (c.vreg[21], c.vreg[28]) = (want.v[21], want.v[28]);
    c.fpcr ^= 1 << 24;
    run("crowd.chooseEnd", &mut c);
    assert_eq!((stats::total(Piece::Choose, S::Checked), stats::total(Piece::Choose, S::Mismatch)), (1, 1));
    assert!(fake::log_lines().iter().any(|(_, l)| l.contains("in choose f_820e3140: FPCR host 0x0 lifted 0x1000000")));
}

#[test]
fn a_store_anywhere_in_the_loaded_image_is_declined() {
    let _g = test_start(Mode::On);
    for (what, base, end) in [
        ("inside a module other than main", TABLE - 0x100, TABLE + 0x1000),
        ("across the image's start", TABLE + 0x100, TABLE + 0x1000),
        ("across the image's end", ACC - 0x1000, ACC + 8),
    ] {
        let mut c = capsule(0.2);
        let (table, acc) = (fake::read(TABLE, 512), fake::read(ACC, 16));
        // (main elsewhere: only the loaded image's span covers the destination)
        fake::set_main_image(host_sys::info::MainImage { base: 0x9000_0000, size: 0x1000, code_end: 0x9000_0800 });
        fake::set_image_span(base, end);
        let before = stats::total_why(Piece::Capsule, Reason::Kernel(2));
        assert_eq!(run("crowd.capsule", &mut c), 0, "{what}");
        assert_eq!((fake::read(TABLE, 512), fake::read(ACC, 16)), (table, acc), "{what}: nothing stored");
        assert_eq!(stats::total_why(Piece::Capsule, Reason::Kernel(2)), before + 1, "{what}");
        crate::MODE.store(Mode::Check as u8, Relaxed);
        assert_eq!(run("crowd.capsule", &mut c), 0, "{what}: check mode declines it alike");
        crate::MODE.store(Mode::On as u8, Relaxed);
    }
    assert!(fake::marks().is_empty());
}

#[test]
fn short_lived_workers_leave_exact_totals_and_no_table() {
    let _g = test_start(Mode::On);
    let before = stats::live_tables();
    for _ in 0..40 {
        std::thread::spawn(|| {
            worker_host();
            let mut c = capsule(0.2);
            for _ in 0..2 {
                run("crowd.capsule", &mut c);
                c.x[0] = POS;
            }
        })
        .join()
        .expect("the worker");
    }
    assert_eq!((stats::total(Piece::Capsule, S::Calls), stats::total(Piece::Capsule, S::Native)), (80, 80));
    assert!(stats::live_tables() <= before, "every worker's table freed at its end");
}

/// Workers calling the capsule hook until dropped: the drop stops and joins them all, so a test that fails (unwinds)
/// with workers running leaves none behind to count into the next test's registry. `live` counts the running ones.
struct Workers {
    stop: std::sync::Arc<core::sync::atomic::AtomicBool>,
    handles: Vec<std::thread::JoinHandle<()>>,
}

impl Workers {
    fn start(n: usize, live: &std::sync::Arc<core::sync::atomic::AtomicUsize>) -> Self {
        let stop = std::sync::Arc::new(core::sync::atomic::AtomicBool::new(false));
        let handles = (0..n)
            .map(|_| {
                let (stop, live) = (stop.clone(), live.clone());
                live.fetch_add(1, Relaxed);
                std::thread::spawn(move || {
                    worker_host();
                    let mut c = capsule(0.2);
                    let mut n = 0u32;
                    while !stop.load(Relaxed) {
                        // (answered, then declined by the gate: two outcomes interleaved)
                        c.fpcr = if n.is_multiple_of(2) { 0 } else { 1 << 22 };
                        run("crowd.capsule", &mut c);
                        c.x[0] = POS;
                        n += 1;
                    }
                    live.fetch_sub(1, Relaxed);
                })
            })
            .collect();
        Self { stop, handles }
    }
}

impl Drop for Workers {
    fn drop(&mut self) {
        self.stop.store(true, Relaxed);
        for h in self.handles.drain(..) {
            let _ = h.join();
        }
    }
}

/// Snapshots taken while the workers count, until `calls` calls are seen: each coherent.
fn coherent_snapshots(calls: i64) {
    let (mut n, mut seen) = (0, 0);
    while n < 2000 || seen < calls {
        let t = stats::snapshot_for_test();
        assert_eq!(t.0, t.1 + t.2, "one snapshot: calls = native + lifted");
        (n, seen) = (n + 1, t.0);
        assert!(n < 10_000_000, "the workers made no calls");
    }
}

#[test]
fn a_snapshot_taken_while_workers_count_is_coherent() {
    let _g = test_start(Mode::On);
    let live = std::sync::Arc::new(core::sync::atomic::AtomicUsize::new(0));
    let workers = Workers::start(3, &live);
    coherent_snapshots(300);
    drop(workers);
    assert_eq!(live.load(Relaxed), 0);
    let t = stats::snapshot_for_test();
    assert_eq!(t.0, t.1 + t.2);
    assert!(t.0 > 0);
}

#[test]
fn a_failed_snapshot_test_leaves_no_worker_running() {
    let _g = test_start(Mode::On);
    let live = std::sync::Arc::new(core::sync::atomic::AtomicUsize::new(0));
    let failed = std::panic::catch_unwind(std::panic::AssertUnwindSafe(|| {
        let _workers = Workers::start(3, &live);
        coherent_snapshots(30);
        panic!("an invariant failing early, on purpose");
    }));
    assert!(failed.is_err());
    assert_eq!(live.load(Relaxed), 0, "every worker stopped and joined while the failure unwound");
}

/// A piece's hook (the unwired ones' as [`run`] runs them): its site, its spans, and a fresh call of it that the kernel
/// answers.
type Wired = (Piece, &'static str, &'static [(u64, u64)], fn() -> Ctx);

/// Each piece's hook, wired or not.
fn wired() -> [Wired; 3] {
    [
        (Piece::Capsule, "crowd.capsule", &crate::layout::CAPSULE_CODE, || capsule(0.2)),
        (Piece::Agent, "crowd.agent", &crate::layout::AGENT_CODE, || agents(5.0)),
        (Piece::Choose, "crowd.choose", &crate::layout::CHOOSE_CODE, choice),
    ]
}

#[test]
fn patched_code_runs_translated() {
    for mode in [Mode::On, Mode::Check] {
        let _g = test_start(mode);
        for (k, site, code, call) in wired() {
            let &(at, n) = code.last().expect("a span");
            let last = at + n - 1;
            // (a patch of the last byte of its last span, no ranges at all (an older build), no patch)
            let cases = [
                ("patched", Some(vec![(last, last + 1)]), false),
                ("unknown", None, false),
                ("stock", Some(vec![]), true),
            ];
            for (what, writes, stock) in cases {
                host_sys::info::set_exefs_writes(writes);
                crate::STOCK[k as usize].forget();
                let mut c = call();
                let entry = snap(&c);
                let (table, pen, acc, marks) =
                    (fake::read(TABLE, 512), fake::read(PEN, 512), fake::read(ACC, 16), fake::marks().len());
                let why = stats::total_why(k, Reason::Patched);
                let answered = run(site, &mut c);
                if stock {
                    assert_eq!(why, stats::total_why(k, Reason::Patched), "{mode:?} {site} {what}: not declined");
                    if mode == Mode::On {
                        assert_eq!(answered, 1, "{site} {what}: answered");
                    }
                    continue;
                }
                assert_eq!(answered, 0, "{mode:?} {site} {what}: left to the translation");
                assert_eq!(
                    stats::total_why(k, Reason::Patched),
                    why + 1,
                    "{mode:?} {site} {what}: declined, its reason"
                );
                assert_eq!(
                    (fake::read(TABLE, 512), fake::read(PEN, 512), fake::read(ACC, 16), fake::marks().len()),
                    (table, pen, acc, marks),
                    "{mode:?} {site} {what}: nothing written"
                );
                assert_eq!(
                    (c.x, c.vreg, c.fpsr),
                    (entry.x, entry.vreg, entry.fpsr),
                    "{mode:?} {site} {what}: nothing handed back"
                );
                assert!(choose::PENDING.with_borrow(Option::is_none), "{mode:?} {site} {what}: nothing waits");
            }
        }
        stats::flush_now();
        for k in Piece::ALL {
            assert_eq!(stats::total(k, S::Lifted), 2, "{mode:?} {}: the two declines alone", k.name());
        }
    }
}

#[test]
fn a_patch_beside_a_pieces_code_leaves_it_answered() {
    let _g = test_start(Mode::On);
    for (k, site, code, call) in wired() {
        let &(at, n) = code.last().expect("a span");
        let (first, end) = (code[0].0, at + n);
        // (the byte before its first span and the byte after its last: not its code)
        host_sys::info::set_exefs_writes(Some(vec![(first - 1, first), (end, end + 1)]));
        crate::STOCK[k as usize].forget();
        let mut c = call();
        assert_eq!(run(site, &mut c), 1, "{site}");
        assert_eq!(stats::total_why(k, Reason::Patched), 0, "{site}");
    }
}
