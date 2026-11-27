//! The guest window's base: which a build lifts with, and what it does to a guest access in the compiled code.

use super::*;

#[test]
fn the_window_base_is_low_on_linux_and_high_on_windows_unless_asked() {
    assert_eq!(memory_base_for(false, None), Ok(LOW_MEMORY_BASE));
    assert_eq!(memory_base_for(true, None), Ok(HIGH_MEMORY_BASE), "Windows keeps the lifter's default");
    assert_eq!(memory_base_for(false, Some(" ")), Ok(LOW_MEMORY_BASE), "empty is unset");
    assert_eq!(memory_base_for(false, Some("high")), Ok(HIGH_MEMORY_BASE));
    assert_eq!(memory_base_for(true, Some("LOW")), Ok(LOW_MEMORY_BASE));
    assert_eq!(memory_base_for(true, Some("0x7000_0000")), Ok(0x7000_0000));
    assert_eq!(memory_base_for(false, Some("100000000000")), Ok(HIGH_MEMORY_BASE));
    for bad in ["0", "0x7000_1000", "0xf0000", "0x7f8000010000", "lower", "-1", "0x"] {
        assert!(memory_base_for(false, Some(bad)).is_err(), "{bad} refused");
    }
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
    let windows = lift_options(&ask(memory_base_for(true, None).unwrap()));
    assert_eq!(windows.codegen, llvm::Options::default());
    let linux = lift_options(&ask(memory_base_for(false, None).unwrap()));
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

/// `ldr x0, [x1, #16]` then `stur x0, [x2, #-8]`, lifted as the build lifts (lift::straight) with the window at `base`
/// and compiled for x86-64 Linux, as a Linux build's code, to assembly: the function's body (None: no clang).
fn guest_accesses_at(base: u64) -> Option<String> {
    let clang = clang()?;
    let f = lift::straight(&[0xf940_0820, 0xf81f_8040], 0x8000_1000).expect("the two words lift");
    let mut m =
        llvm::Module::new(llvm::Options { polls: false, mark_bitmap: false, memory_base: base, ..Default::default() });
    m.add(&f, llvm::Runs::default());
    let dir = crate::scratch(&format!("window-base-{base:x}"));
    let ll = dir.join("t.ll");
    std::fs::write(&ll, m.finish()).unwrap();
    let out = std::process::Command::new(clang)
        .args(["-S", "-O2", "-Wno-override-module", "-mcx16", "-fPIE", "--target=x86_64-unknown-linux-gnu", "-x", "ir"])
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
    let Some(low) = guest_accesses_at(LOW_MEMORY_BASE) else { return };
    assert!(!low.contains("movabs"), "no 64-bit constant at the low base:\n{low}");
    assert!(low.contains(&format!("{}(%", LOW_MEMORY_BASE + 16)), "the load as [x1 + base + 16]:\n{low}");
    assert!(low.contains(&format!("{}(%", LOW_MEMORY_BASE - 8)), "the store as [x2 + base - 8]:\n{low}");
    // (the control: at the high base the base is a 10-byte constant in a register)
    let high = guest_accesses_at(HIGH_MEMORY_BASE).unwrap();
    assert!(high.contains(&format!("movabsq\t${HIGH_MEMORY_BASE}")), "the high base is a constant:\n{high}");
    assert!(!high.contains(&format!("{}(%", LOW_MEMORY_BASE + 16)), "{high}");
}
