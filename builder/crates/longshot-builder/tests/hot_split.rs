//! `LONGSHOT_HOT_SPLIT=1`, the lift's half and the compile's together: a hot unit written for hot-cold splitting
//! (`llvm::Module::split_cold`) and compiled with the hot units' flags (`build_compile::hotsplit::flags`) has the
//! region of a function that the profile never saw run moved out into a cold function of its own, for the Windows and
//! the Linux target; written without the switch, compiled without the flags, or with the function left out, nothing moves.
//!
//! The function is a hot function's shape: a branch that the profile says was never taken, whose side reads and writes
//! guest memory, calls another guest function and returns, and a side that ran, which returns at once.

use mir::{BinOp, Dest, Edge, Flag, Function, Loc, Op, Space, Term, Type};
use std::collections::BTreeSet;

const ENTRY: u64 = 0x8000_1000;

/// The clang the test compiles with (that of the PATH; `LONGSHOT_NO_CLANG=1` passes over the test without one).
fn clang() -> Option<&'static str> {
    let found = ["clang", "clang-23"]
        .into_iter()
        .find(|c| std::process::Command::new(c).arg("--version").output().is_ok_and(|o| o.status.success()));
    if found.is_none() && std::env::var("LONGSHOT_NO_CLANG").as_deref() != Ok("1") {
        panic!("no clang to compile the lifted IR with (LONGSHOT_NO_CLANG=1 passes over these checks)");
    }
    found
}

/// b0 branches on Z: to b1, which the profile never saw run (loads and stores of guest memory, a guest call, a
/// return), else to b2 (X0 + 1, a return).
fn function() -> Function {
    let mut f = Function::new(ENTRY);
    let (b0, b1, b2) = (f.start, f.add_block(ENTRY + 0x10), f.add_block(ENTRY + 0x40));
    let z = f.push(b0, Op::Get(Loc::Flag(Flag::Z)));
    f.terminate(
        b0,
        Term::Branch { cond: z, then: Edge::new(Dest::Block(b1), false), otherwise: Edge::new(Dest::Block(b2), false) },
    );
    let x0 = f.push(b1, Op::Get(Loc::X(0)));
    let mut acc = f.push(b1, Op::Get(Loc::X(1)));
    for k in 0..6u64 {
        let off = f.push(b1, Op::Const { ty: Type::I64, value: u128::from(8 * k + 16) });
        let addr = f.push(b1, Op::Bin(BinOp::Add, acc, off));
        let v = f.push(b1, Op::Load { ty: Type::I64, addr, order: None });
        let mixed = f.push(b1, Op::Bin(BinOp::Xor, v, x0));
        f.push(b1, Op::Store { addr, value: mixed, space: Space::Guest, order: None });
        acc = f.push(b1, Op::Bin(BinOp::Add, acc, mixed));
    }
    f.push(b1, Op::Set(Loc::X(2), acc));
    f.push(b1, Op::Call { target: 0x8000_2000 });
    let back = f.push(b1, Op::Get(Loc::X(0)));
    let sum = f.push(b1, Op::Bin(BinOp::Add, back, acc));
    f.push(b1, Op::Set(Loc::X(0), sum));
    f.terminate(b1, Term::Return);
    let x0 = f.push(b2, Op::Get(Loc::X(0)));
    let one = f.push(b2, Op::Const { ty: Type::I64, value: 1 });
    let inc = f.push(b2, Op::Bin(BinOp::Add, x0, one));
    f.push(b2, Op::Set(Loc::X(0), inc));
    f.terminate(b2, Term::Return);
    f.verify().expect("a well-formed function");
    f
}

/// The profile: entered 1000 times, its branch's block ran 1000 times and was never taken (no taken count, as a profile
/// file has it), b2 ran 1000 times.
fn profile() -> profile::Profile {
    let f = profile::Function {
        hash: 1,
        entries: 1000,
        blocks: [(ENTRY, 1000), (ENTRY + 0x40, 1000)].into(),
        ..profile::Function::default()
    };
    profile::Profile { build: String::new(), functions: [(ENTRY, f)].into() }
}

/// The module's IR (`split`: written for hot-cold splitting, with these functions left out), compiled for `target`
/// at the hot units' level with the hot units' hot-split flags (`flags`), as assembly (None: no clang).
fn compiled(target: &str, split: bool, skip: &[u64], flags: bool) -> Option<String> {
    let clang = clang()?;
    let p = profile();
    let mut m = llvm::Module::new(llvm::Options { polls: false, mark_bitmap: false, ..Default::default() });
    if split {
        m.split_cold(skip.iter().copied().collect::<BTreeSet<u64>>());
    }
    m.add(&function(), llvm::Runs { hash: 1, counts: p.function(ENTRY, 1), cold: false });
    let dir = std::path::Path::new(env!("CARGO_TARGET_TMPDIR"))
        .join(format!("hot-split-{target}-{split}-{}-{flags}", skip.len()));
    std::fs::create_dir_all(&dir).unwrap();
    let ll = dir.join("t.ll");
    std::fs::write(&ll, m.finish()).unwrap();
    let out = std::process::Command::new(clang)
        .args(["-S", "-O2", "-Wno-override-module", "-mcx16", "-ffunction-sections", "-march=x86-64-v3"])
        .arg(format!("--target={target}"))
        .args(build_compile::hotsplit::flags(flags))
        .args(["-x", "ir"])
        .arg(&ll)
        .arg("-o")
        .arg(dir.join("t.s"))
        .output()
        .unwrap();
    assert!(out.status.success(), "{}", String::from_utf8_lossy(&out.stderr));
    Some(std::fs::read_to_string(dir.join("t.s")).unwrap())
}

/// The functions the assembly defines, by name, each with its body.
fn bodies(asm: &str) -> Vec<(String, String)> {
    let mut out: Vec<(String, String)> = Vec::new();
    for line in asm.lines() {
        let label = line.split_whitespace().next().and_then(|w| w.strip_suffix(':'));
        if let Some(name) = label.filter(|n| n.starts_with("f_")) {
            out.push((name.to_string(), String::new()));
        } else if let Some((_, body)) = out.last_mut() {
            body.push_str(line);
            body.push('\n');
        }
    }
    out
}

#[test]
fn the_region_the_profile_never_saw_run_moves_out_and_only_with_the_switch() {
    for target in ["x86_64-w64-mingw32", "x86_64-unknown-linux-gnu"] {
        let Some(on) = compiled(target, true, &[], true) else { return };
        let f = bodies(&on);
        let cold: Vec<&(String, String)> = f.iter().filter(|(n, _)| n.contains(".cold")).collect();
        assert_eq!(cold.len(), 1, "{target}: one cold function:\n{on}");
        let (hot, hot_body) = f.iter().find(|(n, _)| n == "f_80001000").expect("the function itself");
        assert!(hot_body.contains(&cold[0].0), "{target}: {hot} calls the cold part:\n{on}");
        assert!(cold[0].1.contains("f_80002000"), "{target}: the guest call is in the cold part:\n{on}");
        assert!(!hot_body.contains("f_80002000"), "{target}: and no longer in the hot one:\n{on}");
        // (the controls: written without the switch, compiled without the flags, the function left out)
        for (split, skip, flags, what) in [
            (false, &[][..], true, "not written for it"),
            (true, &[][..], false, "no flags"),
            (true, &[ENTRY][..], true, "left out"),
        ] {
            let asm = compiled(target, split, skip, flags).unwrap();
            assert!(!asm.contains(".cold"), "{target}, {what}: nothing moves:\n{asm}");
        }
    }
}

#[test]
fn the_switch_is_read_by_value_and_a_bad_skip_list_is_refused() {
    use build_driver::stages::hot_split;
    for off in [None, Some("0"), Some(""), Some("true"), Some("yes")] {
        assert_eq!(hot_split(off, Some("f_80001000")), Ok(None), "{off:?}: off");
    }
    assert_eq!(hot_split(Some("1"), None), Ok(Some(BTreeSet::new())));
    assert_eq!(
        hot_split(Some("1"), Some("f_80001000, 0x80002000 80003000,,")),
        Ok(Some([0x8000_1000, 0x8000_2000, 0x8000_3000].into()))
    );
    assert_eq!(hot_split(Some("1"), Some("f_80001000,nope")), Err("nope".to_string()));
    let s = build_compile::Settings::from_lookup(|n| (n == "LONGSHOT_HOT_SPLIT").then(|| "1".to_string()));
    assert!(s.hot_split, "the compile's half reads the same switch");
    for v in ["0", "true", ""] {
        let s = build_compile::Settings::from_lookup(|n| (n == "LONGSHOT_HOT_SPLIT").then(|| v.to_string()));
        assert!(!s.hot_split, "{v:?}: off");
    }
}
