//! The writer's text, and (where clang is found) that LLVM accepts it.

use super::*;
use mir::{BlockId, Edge, Function};

/// A function with a loop, a call, a store, a BLR and a tail call: every path the writer has.
fn sample() -> Function {
    let mut f = Function::new(0x8000_1000);
    let b0 = f.start;
    let b1 = f.add_block(0x8000_1004);
    let x0 = f.push(b0, Op::Get(Loc::X(0)));
    let one = f.push(b0, Op::Const { ty: Type::I64, value: 1 });
    let sum = f.push(b0, Op::Bin(BinOp::Add, x0, one));
    f.push(b0, Op::Set(Loc::X(0), sum));
    f.push(b0, Op::Store { addr: sum, value: x0, space: Space::Guest, order: None });
    f.push(b0, Op::Mark { addr: sum, bytes: 8 });
    f.push(b0, Op::Call { target: 0x8000_2000 });
    f.terminate(b0, Term::Jump(Edge::new(Dest::Block(b1), false)));
    let x1 = f.push(b1, Op::Get(Loc::X(1)));
    f.push(b1, Op::CallIndirect { target: x1, usual: None });
    let z = f.push(b1, Op::Get(Loc::Flag(Flag::Z)));
    f.terminate(
        b1,
        Term::Branch {
            cond: z,
            then: Edge::new(Dest::Block(BlockId(0)), true),
            otherwise: Edge::new(Dest::Tail(0x8000_3000), false),
        },
    );
    f.verify().unwrap();
    f
}

#[test]
fn writes_the_abi_and_the_sync() {
    let mut m = Module::new(Options::default());
    m.add(&sample());
    let text = m.finish();
    assert!(text.contains("define void @f_80001000(ptr noalias nocapture %c)"), "{text}");
    assert!(text.contains("declare void @f_80002000(ptr nocapture)"));
    assert!(text.contains("musttail call void @f_80003000(ptr %c)"));
    assert!(text.contains("call void @a64_icall_site"));
    assert!(text.contains("call void @a64_poll_cur()"));
    assert!(text.contains("@a64_gpu_pages"));
    // (sync.rs: x1 is read in b1 alone, after the call: its field is read once, after the call, and never written.
    // x0 is read at entry, written before the call (dirty) and read again after the BLR, which the loop back to b0
    // reads it after; the tail call spills nothing, as nothing is dirty after the BLR. Z is read after the BLR alone)
    let field = |offset: u64| text.matches(&format!("getelementptr inbounds i8, ptr %c, i64 {offset}\n")).count();
    assert_eq!(field(8), 1, "x1 read once, after the call:\n{text}");
    assert_eq!(field(0), 3, "x0 read at entry, spilled before the call, read after the BLR:\n{text}");
    assert_eq!(field(ctx::NZCV + 1), 1, "Z read after the BLR:\n{text}");
}

#[test]
fn a_function_without_calls_reads_what_it_reads_and_writes_back_what_it_writes() {
    let mut f = Function::new(0x8000_1000);
    let b = f.start;
    let x0 = f.push(b, Op::Get(Loc::X(0)));
    f.push(b, Op::Set(Loc::X(2), x0));
    f.terminate(b, Term::Return);
    let mut m = Module::new(Options::default());
    m.add(&f);
    let text = m.finish();
    let field = |offset: u64| text.matches(&format!("getelementptr inbounds i8, ptr %c, i64 {offset}\n")).count();
    assert_eq!((field(0), field(16)), (1, 1), "x0 read once, x2 written once:\n{text}");
    assert_eq!(text.matches("getelementptr inbounds i8, ptr %c").count(), 2, "nothing else synced:\n{text}");
}

#[test]
fn clang_accepts_it() {
    let Some(clang) = ["clang", "clang-23"]
        .into_iter()
        .find(|c| std::process::Command::new(c).arg("--version").output().is_ok_and(|o| o.status.success()))
    else {
        eprintln!("llvm: clang not found, the IR's text checked only");
        return;
    };
    let mut m = Module::new(Options::default());
    m.add(&sample());
    let dir = std::env::temp_dir().join(format!("longshot-lift-llvm-{}", std::process::id()));
    std::fs::create_dir_all(&dir).unwrap();
    let ll = dir.join("t.ll");
    std::fs::write(&ll, m.finish()).unwrap();
    let out = std::process::Command::new(clang)
        .args(["-c", "-O1", "-Wno-override-module", "-mcx16"])
        .arg(&ll)
        .arg("-o")
        .arg(dir.join("t.o"))
        .output()
        .unwrap();
    let _ = std::fs::remove_dir_all(&dir);
    assert!(out.status.success(), "{}", String::from_utf8_lossy(&out.stderr));
}
