//! The guest window's base: which a build lifts with, and what it does to a guest access in the compiled code.

use super::*;
use std::collections::BTreeSet;

#[test]
fn the_window_base_is_low_on_linux_and_high_on_windows_unless_asked() {
    assert_eq!(memory_base_for(false, None), Ok(LOW_MEMORY_BASE));
    assert_eq!(memory_base_for(true, None), Ok(HIGH_MEMORY_BASE), "Windows keeps the lifter's default");
    assert_eq!(memory_base_for(false, Some(" ")), Ok(LOW_MEMORY_BASE), "empty is unset");
    assert_eq!(memory_base_for(false, Some("high")), Ok(HIGH_MEMORY_BASE));
    assert_eq!(memory_base_for(true, Some("LOW")), Ok(LOW_MEMORY_BASE));
    assert_eq!(memory_base_for(true, Some("0x7000_0000")), Ok(0x7000_0000));
    assert_eq!(memory_base_for(false, Some("100000000000")), Ok(HIGH_MEMORY_BASE));
    assert_eq!(
        memory_base_for(false, Some("0x7f7fffff0000")),
        Ok(0x7f7f_ffff_0000),
        "the highest: its end 64 KB under 128 TB"
    );
    // (0x7f8000000000: the window would end at 128 TB itself, past Linux's TASK_SIZE)
    for bad in ["0", "0x7000_1000", "0xf0000", "0x7f8000000000", "0x7f8000010000", "lower", "-1", "0x"] {
        assert!(memory_base_for(false, Some(bad)).is_err(), "{bad} refused");
    }
    // (Windows: a window that starts in the system's page at 0x7ffe0000 can't be reserved; across it or past it can)
    assert!(memory_base_for(true, Some("0x7ffe0000")).is_err(), "Windows: the system page itself refused");
    assert_eq!(memory_base_for(false, Some("0x7ffe0000")), Ok(0x7ffe_0000), "Linux has no such page");
    assert_eq!(memory_base_for(true, Some("0x7ffd0000")), Ok(0x7ffd_0000), "Windows: across the page, two parts");
    assert_eq!(memory_base_for(true, Some("0x7fff0000")), Ok(0x7fff_0000), "Windows: right past the page");
}

#[test]
fn a_windows_lift_asks_what_it_asked_before() {
    // (the lift's key holds its options: Windows' base is the lifter's default, so its key and IR are unchanged)
    assert_eq!(HIGH_MEMORY_BASE, llvm::Options::default().memory_base);
    let ask = |memory_base| LiftAsk {
        image: "image".into(),
        gen_dir: "gen".into(),
        root: "root".into(),
        npdm: "main.npdm".into(),
        profiling: lift::whole::Profiling::Off,
        jobs: 1,
        store: None,
        memory_base,
    };
    let none = |_: &str| None;
    let windows = lift_options_from(&ask(memory_base_for(true, None).unwrap()), &none).unwrap();
    assert_eq!(windows.codegen, llvm::Options::default());
    let linux = lift_options_from(&ask(memory_base_for(false, None).unwrap()), &none).unwrap();
    assert_eq!(linux.codegen, llvm::Options { memory_base: LOW_MEMORY_BASE, ..llvm::Options::default() });
}

/// clang, as the lifter's tests find it (`LONGSHOT_NO_CLANG=1`: none, and the check passes over).
fn clang() -> Option<&'static str> {
    let found = ["clang", "clang-23"]
        .into_iter()
        .find(|c| std::process::Command::new(c).arg("--version").output().is_ok_and(|o| o.status.success()));
    if found.is_none() && std::env::var("LONGSHOT_NO_CLANG").as_deref() != Ok("1") {
        panic!("no clang to compile the lifted IR with (LONGSHOT_NO_CLANG=1 passes over these checks)");
    }
    found
}

/// A function of three blocks with guest accesses in each, as lifted code reads and writes guest memory: a load of
/// `[x1 + 16]` and a branch on Z; one side loads `[x1 + 24]` and stores at `[x2 - 8]`, the other stores at `[x2 + 32]` and
/// loads `[x1 + 40]`. Written with the window at `base` and compiled for x86-64 Linux at the hot units' level, with the
/// compile's lifted-unit flags for that base (build_compile's `window_flags`; `flags` false: none), to assembly: the
/// function's body (None: no clang).
fn guest_accesses_at(base: u64, flags: bool) -> Option<String> {
    use mir::{BinOp, Dest, Edge, Flag, Function, Loc, Op, Space, Term, Type};
    let clang = clang()?;
    let mut f = Function::new(0x8000_1000);
    let (b0, b1, b2) = (f.start, f.add_block(0x8000_1010), f.add_block(0x8000_1020));
    let at = |f: &mut Function, b, reg, d: i64| {
        let r = f.push(b, Op::Get(Loc::X(reg)));
        let k = f.push(b, Op::Const { ty: Type::I64, value: u128::from(d.unsigned_abs()) });
        f.push(b, Op::Bin(if d < 0 { BinOp::Sub } else { BinOp::Add }, r, k))
    };
    let a0 = at(&mut f, b0, 1, 16);
    let v0 = f.push(b0, Op::Load { ty: Type::I64, addr: a0, order: None });
    f.push(b0, Op::Set(Loc::X(0), v0));
    let z = f.push(b0, Op::Get(Loc::Flag(Flag::Z)));
    let then = Edge::new(Dest::Block(b1), false);
    f.terminate(b0, Term::Branch { cond: z, then, otherwise: Edge::new(Dest::Block(b2), false) });
    let a1 = at(&mut f, b1, 1, 24);
    let v1 = f.push(b1, Op::Load { ty: Type::I64, addr: a1, order: None });
    let s1 = at(&mut f, b1, 2, -8);
    f.push(b1, Op::Store { addr: s1, value: v1, space: Space::Guest, order: None });
    f.terminate(b1, Term::Return);
    let s2 = at(&mut f, b2, 2, 32);
    let x0 = f.push(b2, Op::Get(Loc::X(0)));
    f.push(b2, Op::Store { addr: s2, value: x0, space: Space::Guest, order: None });
    let a2 = at(&mut f, b2, 1, 40);
    let v2 = f.push(b2, Op::Load { ty: Type::I64, addr: a2, order: None });
    f.push(b2, Op::Set(Loc::X(3), v2));
    f.terminate(b2, Term::Return);
    f.verify().expect("a well-formed function");
    let mut m =
        llvm::Module::new(llvm::Options { polls: false, mark_bitmap: false, memory_base: base, ..Default::default() });
    m.add(&f, llvm::Runs::default());
    let dir = crate::scratch(&format!("window-base-{base:x}-{flags}"));
    let ll = dir.join("t.ll");
    std::fs::write(&ll, m.finish()).unwrap();
    let extra = if flags { build_compile::plan::window_flags(Some(base)) } else { Vec::new() };
    let out = std::process::Command::new(clang)
        .args(["-S", "-O2", "-Wno-override-module", "-mcx16", "-fPIE", "--target=x86_64-unknown-linux-gnu"])
        .args(&extra)
        .args(["-x", "ir"])
        .arg(&ll)
        .arg("-o")
        .arg(dir.join("t.s"))
        .output()
        .unwrap();
    let asm = std::fs::read_to_string(dir.join("t.s")).unwrap_or_default();
    let _ = std::fs::remove_dir_all(&dir);
    assert!(out.status.success(), "{}", String::from_utf8_lossy(&out.stderr));
    let body = asm.split("f_80001000:").nth(1).unwrap_or_default();
    Some(body.split(".Lfunc_end").next().unwrap_or_default().to_string())
}

#[test]
fn at_the_low_base_a_guest_access_takes_the_base_in_its_displacement() {
    let Some(low) = guest_accesses_at(LOW_MEMORY_BASE, true) else { return };
    assert!(!low.contains("movabs"), "no 64-bit constant at the low base:\n{low}");
    assert!(!low.contains(&format!("${LOW_MEMORY_BASE}")), "no move of the base into a register:\n{low}");
    for (d, what) in [
        (16i64, "the first load, [x1 + 16]"),
        (24, "the second load, [x1 + 24]"),
        (-8, "the stur, [x2 - 8]"),
        (32, "the str, [x2 + 32]"),
    ] {
        assert!(low.contains(&format!("{}(%", LOW_MEMORY_BASE as i64 + d)), "{what} with the base in it:\n{low}");
    }
    // (the controls: without the compile's flag LLVM hoists the base into a register, a three-part access as before;
    // at the high base the base is a 10-byte constant in a register, and the flag is none)
    let hoisted = guest_accesses_at(LOW_MEMORY_BASE, false).unwrap();
    assert!(hoisted.contains(&format!("${LOW_MEMORY_BASE}")), "constant hoisting takes the base out:\n{hoisted}");
    let high = guest_accesses_at(HIGH_MEMORY_BASE, true).unwrap();
    assert!(high.contains(&format!("movabsq\t${HIGH_MEMORY_BASE}")), "the high base is a constant:\n{high}");
    assert!(!high.contains(&format!("{}(%", LOW_MEMORY_BASE + 16)), "{high}");
}

#[test]
fn the_float_middle_path_is_read_by_value_with_its_list_of_functions_left_out() {
    // (on by default: unset, 1, an on word or any other; off for an off word, any case, spaces around; the list is
    // read only when on)
    for off in [Some("0"), Some(""), Some("off"), Some("no"), Some("false"), Some(" OFF "), Some("False")] {
        assert_eq!(fp_nan_mid(off, Some("not hex")).unwrap(), None, "{off:?}");
    }
    for on in [None, Some("1"), Some("on"), Some("yes"), Some("true"), Some("2")] {
        assert_eq!(fp_nan_mid(on, None).unwrap(), Some(BTreeSet::new()), "{on:?}");
        assert!(fp_nan_mid(on, Some("not hex")).is_err(), "{on:?}: the list read");
    }
    assert_eq!(
        fp_nan_mid(Some("1"), Some("f_81c7f880, 0x820e2520 8173b340,,")).unwrap(),
        Some(BTreeSet::from([0x81c7_f880, 0x820e_2520, 0x8173_b340]))
    );
    let e = fp_nan_mid(Some("1"), Some("f_81c7f880,f_zz")).unwrap_err().to_string();
    assert!(e.contains("\"f_zz\""), "{e}");
}

#[test]
fn the_lift_and_a_compile_alone_take_the_float_middle_path_from_one_place_which_refuses_a_bad_list() {
    // (lift_options is what both the lift and lift_texts (a compile alone: `longshot-builder compile`) read; a bad
    // list stops it, as the lift's own check did, instead of a compile with the option silently off)
    let ask = LiftAsk {
        image: "image".into(),
        gen_dir: "gen".into(),
        root: "root".into(),
        npdm: "main.npdm".into(),
        profiling: lift::whole::Profiling::Off,
        jobs: 1,
        store: None,
        memory_base: HIGH_MEMORY_BASE,
    };
    let with = |on: &'static str, skip: &'static str| {
        move |name: &str| match name {
            "LONGSHOT_FP_NAN_MID" => Some(on.to_string()),
            "LONGSHOT_FP_NAN_MID_SKIP" => Some(skip.to_string()),
            _ => None,
        }
    };
    let e = lift_options_from(&ask, &with("1", "f_81c7f880,f_zz")).unwrap_err().to_string();
    assert!(e.contains("LONGSHOT_FP_NAN_MID_SKIP") && e.contains("\"f_zz\""), "{e}");
    // (the texts a compile alone makes: refused the same, not made with the option off)
    let e = lift_texts_from(&ask, None, &with("1", "f_zz")).expect_err("a bad list refused").to_string();
    assert!(e.contains("LONGSHOT_FP_NAN_MID_SKIP"), "{e}");
    assert!(lift_texts_from(&ask, None, &with("1", "f_81c7f880")).unwrap().is_some());
    let o = lift_options_from(&ask, &with("1", "f_81c7f880")).unwrap();
    assert_eq!(o.fp_nan_mid, Some(BTreeSet::from([0x81c7_f880])));
    // (a list that is not Unicode: refused, not read as none)
    #[cfg(windows)]
    let bad: std::ffi::OsString = std::os::windows::ffi::OsStringExt::from_wide(&[0x66, 0xd800]);
    #[cfg(unix)]
    let bad: std::ffi::OsString = std::os::unix::ffi::OsStringExt::from_vec(vec![b'f', 0xff]);
    let os = |on: &'static str| {
        let bad = bad.clone();
        move |name: &str| match name {
            "LONGSHOT_FP_NAN_MID" => Some(on.into()),
            "LONGSHOT_FP_NAN_MID_SKIP" => Some(bad.clone()),
            _ => None,
        }
    };
    let e = unicode_switches(&os("1")).unwrap_err().to_string();
    assert!(e.contains("LONGSHOT_FP_NAN_MID_SKIP") && e.contains("not Unicode"), "{e}");
    // (off: the list is not used, whatever it holds, and nothing of it is refused)
    for off in ["0", "", "off", "no", "false"] {
        assert!(unicode_switches(&os(off)).is_ok(), "{off:?}");
    }
    // (unset is on: the list is read, and one that is not Unicode refused)
    let unset = |name: &str| (name == "LONGSHOT_FP_NAN_MID_SKIP").then(|| bad.clone());
    assert!(unicode_switches(&unset).unwrap_err().to_string().contains("not Unicode"));
    assert!(unicode_switches(&|_: &str| None).is_ok());
    // (off: the list is not used)
    assert_eq!(lift_options_from(&ask, &with("0", "f_zz")).unwrap().fp_nan_mid, None);
}

#[test]
fn the_float_middle_path_is_on_when_its_switch_is_unset_and_off_when_it_is_0() {
    // (the lift's options a build takes from the environment: nothing set gives the middle path with nothing left
    // out, as LONGSHOT_FP_NAN_MID=1 does; 0 gives none, the lift as before the switch existed)
    let ask = LiftAsk {
        image: "image".into(),
        gen_dir: "gen".into(),
        root: "root".into(),
        npdm: "main.npdm".into(),
        profiling: lift::whole::Profiling::Off,
        jobs: 1,
        store: None,
        memory_base: HIGH_MEMORY_BASE,
    };
    let only = |on: Option<&'static str>, skip: Option<&'static str>| {
        move |name: &str| match name {
            "LONGSHOT_FP_NAN_MID" => on.map(str::to_string),
            "LONGSHOT_FP_NAN_MID_SKIP" => skip.map(str::to_string),
            _ => None,
        }
    };
    let unset = lift_options_from(&ask, &only(None, None)).unwrap();
    assert_eq!(unset.fp_nan_mid, Some(BTreeSet::new()), "unset: on");
    assert_eq!(unset.fp_nan_mid, lift_options_from(&ask, &only(Some("1"), None)).unwrap().fp_nan_mid);
    assert_eq!(
        lift_options_from(&ask, &only(None, Some("f_81c7f880"))).unwrap().fp_nan_mid,
        Some(BTreeSet::from([0x81c7_f880])),
        "unset: the skip list taken"
    );
    assert_eq!(lift_options_from(&ask, &only(Some("0"), Some("f_81c7f880"))).unwrap().fp_nan_mid, None, "0: off");
    // (a compile alone reads it the same way)
    assert!(lift_texts_from(&ask, None, &only(None, Some("f_zz"))).is_err(), "unset: the list read");
    assert!(lift_texts_from(&ask, None, &only(Some("0"), Some("f_zz"))).is_ok(), "0: the list not read");
}
