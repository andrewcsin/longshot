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
    // (x0 is written, x1 only read: x1's field is read at entry and after each of the two calls, never written; x0's
    // is read as often and written before each call and each exit as well)
    let field = |offset: u64| text.matches(&format!("getelementptr inbounds i8, ptr %c, i64 {offset}\n")).count();
    assert_eq!(field(8), 3, "x1 read three times and never written back:\n{text}");
    assert!(field(0) > 3, "x0 written back:\n{text}");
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
