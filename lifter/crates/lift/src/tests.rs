//! The builder on a small synthetic image (instructions assembled here, none from the game).

use super::*;
use image::{Image, Module, Segment};

const BASE: u64 = 0x8000_0000;

/// An image of these words from BASE, all code.
fn image(words: &[u32]) -> Image {
    let mut mem = Vec::new();
    for w in words {
        mem.extend_from_slice(&w.to_le_bytes());
    }
    let size = mem.len() as u64;
    let module = Module {
        name: "main".into(),
        base: BASE,
        size,
        build_id: String::new(),
        segments: vec![Segment { name: ".text".into(), addr: BASE, size }],
    };
    Image::new(BASE, mem, vec![module]).unwrap()
}

/// A plan with these functions (entry, number of instructions from it).
fn plan(functions: &[(u64, u64)]) -> Plan {
    let mut p = Plan::default();
    for &(entry, n) in functions {
        p.entries.insert(entry);
        p.functions.insert(entry, plan::Function::from_pcs((0..n).map(|i| entry + 4 * i), BTreeSet::new()));
    }
    p
}

const CBZ_X0_8: u32 = 0xb400_0040; // cbz x0, #8
const ADD_X0_1: u32 = 0x9100_0400; // add x0, x0, #1
const RET: u32 = 0xd65f_03c0;
const B_BACK_4: u32 = 0x17ff_ffff; // b #-4
const B_FWD_8: u32 = 0x1400_0002; // b #8
const BL_FWD_8: u32 = 0x9400_0002; // bl #8
const FADD_H: u32 = 0x1ee2_2820; // fadd h0, h1, h2 (half-precision arithmetic: not covered)

fn terms(f: &Function) -> Vec<String> {
    f.blocks().map(|(_, b)| b.term.as_ref().unwrap().to_string()).collect()
}

#[test]
fn a_conditional_branch_and_its_fall_through() {
    let img = image(&[CBZ_X0_8, ADD_X0_1, RET]);
    let p = plan(&[(BASE, 3)]);
    let f = Program::new(&img, &p).lift(BASE).unwrap();
    f.verify().unwrap();
    let t = terms(&f);
    assert_eq!(t.len(), 3, "{f}");
    assert!(t[0].starts_with("branch"), "{f}");
    assert!(t.iter().any(|t| t == "return"), "{f}");
}

#[test]
fn a_loop_polls_on_its_back_edge() {
    let img = image(&[ADD_X0_1, B_BACK_4]);
    let p = plan(&[(BASE, 2)]);
    let f = Program::new(&img, &p).lift(BASE).unwrap();
    f.verify().unwrap();
    assert!(f.to_string().contains("jump b0 (poll)"), "{f}");
}

#[test]
fn another_entry_is_a_tail_call_and_a_call_needs_an_entry() {
    // f0: b to f1 (an entry); f1 (at +8): bl to +16, which is no entry: the guest stops there
    let img = image(&[B_FWD_8, RET, BL_FWD_8, RET, RET]);
    let p = plan(&[(BASE, 1), (BASE + 8, 2)]);
    let prog = Program::new(&img, &p);
    let f0 = prog.lift(BASE).unwrap();
    assert_eq!(terms(&f0), vec![format!("jump tail f_{:08x}", BASE + 8)]);
    let f1 = prog.lift(BASE + 8).unwrap();
    assert!(terms(&f1)[0].starts_with("trap"), "{f1}");
}

#[test]
fn an_uncovered_instruction_leaves_the_function_to_the_old_lifter() {
    let img = image(&[FADD_H, RET]);
    let p = plan(&[(BASE, 2)]);
    assert!(matches!(Program::new(&img, &p).lift(BASE), Err(Skip::Unsupported { pc: BASE, .. })));
}

#[test]
fn a_plan_s_old_only_function_is_skipped() {
    let img = image(&[RET]);
    let mut p = plan(&[(BASE, 1)]);
    p.old_only.insert(BASE, "after".into());
    assert_eq!(Program::new(&img, &p).lift(BASE), Err(Skip::OldOnly("after".into())));
}
