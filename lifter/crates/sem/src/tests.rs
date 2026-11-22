//! Structural checks: every instruction the decoder accepts lowers to IR the verifier accepts, or says why not. What
//! the IR computes is checked against Unicorn (tests/test_lifter_semantics.py).

use super::*;
use mir::{Function, Term};

fn xorshift(state: &mut u64) -> u32 {
    *state ^= *state >> 12;
    *state ^= *state << 25;
    *state ^= *state >> 27;
    (state.wrapping_mul(0x2545_f491_4f6c_dd1d) >> 32) as u32
}

#[test]
fn every_decoded_word_lowers_to_valid_ir() {
    let mut state = 0x1234_5678_9abc_def1u64;
    let (mut lowered, mut unsupported, mut undefined) = (0, 0, 0);
    for _ in 0..400_000 {
        let w = xorshift(&mut state);
        let Some(insn) = a64::decode(w) else { continue };
        let mut f = Function::new(0x8000_0000);
        let b = f.start;
        match lower(&mut f, b, 0x8000_0000, &insn) {
            Ok(()) => {
                lowered += 1;
                f.terminate(b, Term::Return);
                if let Err(e) = f.verify() {
                    panic!("{w:#010x} ({insn}): {e}\n{f}");
                }
            }
            Err(Fault::Unsupported(_)) => unsupported += 1,
            Err(Fault::Undefined) => undefined += 1,
        }
    }
    assert!(lowered > 50_000, "{lowered} lowered, {unsupported} unsupported, {undefined} undefined");
}

#[test]
fn add_immediate_reads_and_writes_the_right_registers() {
    // add x0, sp, #16
    let insn = a64::decode(0x910043e0).unwrap();
    let mut f = Function::new(0x8000_0000);
    let b = f.start;
    lower(&mut f, b, 0x8000_0000, &insn).unwrap();
    f.terminate(b, Term::Return);
    let text = f.to_string();
    assert!(text.contains("get sp") && text.contains("set x0"), "{text}");
}
