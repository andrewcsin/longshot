//! The crowd kernels (`kernels/crowd_kernels.c`, C written from the specs in docs/dev/reference/native-crowd/) compiled
//! into this crate, so they reach the game inside `liblongshot_rs.a` with the Rust that calls them.
//!
//! Clang only ([`clang`]). Plain C (gnu11) that needs no runtime: SSE2 intrinsics, the float
//! environment read and set with inline asm, the signalling compares in inline asm. No contraction of products into
//! sums (`-ffp-contract=fast` would override the kernel's own pragma), no strict aliasing (the kernel reads guest
//! bytes through casts). x86-64 at the level the rest of the game is built for ([`target_cpu`]: x86-64-v3 for a
//! release, this CPU's for a build from source, builder/crates/build-compile/src/toolchain.rs), the kernel's AVX and
//! SSE4.1 forms where it has them, its SSE2 ones otherwise. The compiler is the one the builder hands cargo for the
//! game's target (`CC_<target>`, `build-compile`'s `cc_env`, with its sysroot in `CFLAGS_<target>`), else cc's default
//! when that is clang, else `clang` from PATH (cargo run on its own on Linux, where cc's default is GCC).

fn main() {
    refuse_msvc();
    let mut b = cc::Build::new();
    b.std("gnu11").flag("-ffp-contract=off").flag("-fno-strict-aliasing").opt_level(2).warnings(false);
    if std::env::var("CARGO_CFG_TARGET_ARCH").as_deref() == Ok("x86_64") {
        b.flag(format!("-march={}", target_cpu()));
    }
    clang(&mut b);
    b.file("kernels/crowd_kernels.c");
    // (the interface's sizes and offsets and the header's addresses, which the Rust side is checked against: src/ffi.rs)
    b.file("kernels/layout.c");
    println!("cargo:rerun-if-changed=kernels");
    b.compile("crowd_kernels");
}

/// The CPU level the Rust of the game is built for (its `-Ctarget-cpu`, which build-compile takes from the C's
/// `-march`: `x86-64-v3` for a release, `native` for a build from source, `RX_MARCH`'s level), so the kernels run on
/// every CPU the rest of the game does; `x86-64-v3` when cargo is run without one.
fn target_cpu() -> String {
    println!("cargo:rerun-if-env-changed=CARGO_ENCODED_RUSTFLAGS");
    let flags = std::env::var("CARGO_ENCODED_RUSTFLAGS").unwrap_or_default();
    let mut words = flags.split('\x1f');
    let mut cpu = None;
    while let Some(w) = words.next() {
        if let Some(v) = w.strip_prefix("-Ctarget-cpu=") {
            cpu = Some(v.to_string());
        } else if w == "-C"
            && let Some(v) = words.next().and_then(|n| n.strip_prefix("target-cpu="))
        {
            cpu = Some(v.to_string());
        }
    }
    cpu.unwrap_or_else(|| "x86-64-v3".to_string())
}

/// Only clang: the kernels' float operations are kept in order around their changes of the x86 float environment by
/// `#pragma STDC FENV_ACCESS ON`, which clang honours and GCC does not (it would be free to move a float operation
/// across the change of flush-to-zero or the read of the exception flags). Longshot's toolchain is clang on both
/// platforms (tools.lock's llvm-mingw on Windows, clang on Linux). A compiler named for the build (`CC_<target>`,
/// `TARGET_CC`, `CC`: the builder's, with its sysroot) is kept, and refused if it is not clang; with none named, cc's
/// default when it is clang, else `clang` from PATH (on Linux cc's default is GCC even with clang installed), else
/// the build stops and says why.
fn clang(b: &mut cc::Build) {
    let target = std::env::var("TARGET").unwrap_or_default();
    let named = [format!("CC_{target}"), format!("CC_{}", target.replace('-', "_")), "TARGET_CC".into(), "CC".into()];
    for n in &named {
        println!("cargo:rerun-if-env-changed={n}");
    }
    let explicit = named.iter().any(|n| std::env::var_os(n).is_some_and(|v| !v.is_empty()));
    if b.get_compiler().is_like_clang() {
        return;
    }
    if !explicit && runs("clang") {
        b.compiler("clang");
        if b.get_compiler().is_like_clang() {
            return;
        }
    }
    panic!(
        "the crowd's kernels need clang, not {}: their float operations are ordered around the x86 float environment's \
         changes by #pragma STDC FENV_ACCESS ON, which only clang honours. Longshot builds with clang (tools.lock's \
         llvm-mingw on Windows, clang on Linux): `python -I scripts/dev.py cargo -- ...` gives cargo the right one \
         (docs/dev/setup.md); elsewhere install clang, or set CC_<target> to it",
        b.get_compiler().path().display()
    );
}

/// Whether `cmd --version` runs.
fn runs(cmd: &str) -> bool {
    std::process::Command::new(cmd).arg("--version").output().is_ok_and(|o| o.status.success())
}

/// No build for MSVC: the builder and the game are built for `x86_64-pc-windows-gnullvm` with llvm-mingw, on Windows too.
fn refuse_msvc() {
    if std::env::var("CARGO_CFG_TARGET_ENV").as_deref() == Ok("msvc") {
        panic!(
            "the crowd's kernels need clang, not MSVC's compiler (inline asm, GNU C): Longshot is built for \
             x86_64-pc-windows-gnullvm with tools.lock's llvm-mingw, which `python -I scripts/dev.py cargo -- ...` gives \
             cargo (docs/dev/setup.md, \"Windows\")"
        );
    }
}
