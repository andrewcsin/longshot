//! The physics kernels (`kernels/physics_*.c`, C written from the specs in docs/dev/reference/native-physics/)
//! compiled into this crate, so they reach the game inside `liblongshot_rs.a` with the Rust that calls them.
//!
//! One file a kit ([`KERNELS`]): a piece is dropped by taking its file out of the list (with its module in `src/`, its
//! line in `src/lib.rs`'s `ENGINE` and its site), the others untouched. Plain C (gnu11) that needs no runtime: SSE and
//! AVX intrinsics, MXCSR read and put back. No contraction of products into sums (the specs round each product apart
//! from its sum), no strict aliasing (the kernels read guest bytes through casts). x86-64 at the level the rest of the
//! game is built for ([`target_cpu`]: x86-64-v3 for a release, this CPU's for a build from source,
//! builder/crates/build-compile/src/toolchain.rs); each kernel is exact at x86-64 and at x86-64-v3 (its interface
//! asks both). Clang only ([`clang`]): four of the kernels read the x86 float control (MXCSR) and put it back, three of
//! them setting it for a stretch.
//!
//! The rule for MXCSR ([`FENV`]): a kernel that writes MXCSR (`_mm_setcsr`) is compiled with its float operations kept
//! inside the window it sets. The EPA box says so itself (`#pragma STDC FENV_ACCESS ON`); every other one is listed in
//! [`FENV`] and compiled with `-ffp-model=strict`, which clang documents as behaving as though that pragma opened the
//! file (it is `-frounding-math` with `-ffp-exception-behavior=strict`: no float operation moves across the MXCSR
//! intrinsics). The no-contraction rule stays (`-ffp-contract=off` after it). A new kernel that writes MXCSR goes in
//! [`FENV`] or carries the pragma.

/// The kernels, one a kit: the convex vertex box, the world box, the body box update, the contact set-up, the EPA
/// points box, the support point, the relative placement, the triangle set-up.
const KERNELS: &[&str] = &[
    "kernels/physics_vbox.c",
    "kernels/physics_worldbox.c",
    "kernels/physics_bodybox.c",
    "kernels/physics_contact.c",
    "kernels/physics_epabox.c",
    "kernels/physics_support.c",
    "kernels/physics_relxf.c",
    "kernels/physics_triangle.c",
];

/// The kernels of [`KERNELS`] that write MXCSR without `#pragma STDC FENV_ACCESS ON`, compiled with
/// `-ffp-model=strict` (the crate's rule above): the convex vertex box, the body box update, the relative placement.
const FENV: &[&str] = &["kernels/physics_vbox.c", "kernels/physics_bodybox.c", "kernels/physics_relxf.c"];

fn main() {
    refuse_msvc();
    let (fenv, plain): (Vec<&str>, Vec<&str>) = KERNELS.iter().copied().partition(|k| FENV.contains(k));
    assert_eq!(fenv.len(), FENV.len(), "every FENV kernel is one of KERNELS");
    let mut b = build(false);
    b.files(plain);
    // (the interfaces' sizes and offsets, which the Rust side is checked against: src/ffi.rs)
    b.file("kernels/layout.c");
    println!("cargo:rerun-if-changed=kernels");
    b.compile("physics_kernels");
    build(true).files(fenv).compile("physics_kernels_fenv");
}

/// The kernels' compile: gnu11, -O2, no contraction, no strict aliasing, the game's x86-64 level, clang; `strict` adds
/// `-ffp-model=strict` before the no-contraction flag (the [`FENV`] kernels).
fn build(strict: bool) -> cc::Build {
    let mut b = cc::Build::new();
    b.std("gnu11");
    if strict {
        b.flag("-ffp-model=strict");
    }
    b.flag("-ffp-contract=off").flag("-fno-strict-aliasing").opt_level(2).warnings(false);
    if std::env::var("CARGO_CFG_TARGET_ARCH").as_deref() == Ok("x86_64") {
        b.flag(format!("-march={}", target_cpu()));
    }
    clang(&mut b);
    b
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

/// Only clang: the kernels were written and proven with clang (their kits' checks build them with it), and four of
/// them read MXCSR (the x86 float control) and put it back, the relative placement and the EPA box setting flush to
/// zero or their own control for a stretch (the vertex box only where the host had flush to zero set). The EPA box
/// keeps its float operations in that stretch with `#pragma STDC FENV_ACCESS ON`, the others with `-ffp-model=strict`
/// ([`FENV`]). Longshot's toolchain is clang on both platforms (tools.lock's llvm-mingw on
/// Windows, clang on Linux). A compiler named for the target (`CC_<target>`, `TARGET_CC`, `CC`) is kept, and refused
/// unless it is clang; with none named, cc's default if it is clang, else `clang` from PATH (a Linux system whose `cc`
/// is GCC), else a clear error.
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
        "the physics kernels need clang, not {}: they were written and proven with clang. Longshot builds with \
         clang (tools.lock's llvm-mingw on Windows, clang on Linux): `python -I scripts/dev.py cargo -- ...` gives \
         cargo the right one (docs/dev/setup.md); elsewhere install clang, or set CC_<target> to it",
        b.get_compiler().path().display()
    );
}

/// Whether `cmd --version` runs.
fn runs(cmd: &str) -> bool {
    std::process::Command::new(cmd).arg("--version").output().is_ok_and(|o| o.status.success())
}

/// No build for MSVC: the builder and the game are built for `x86_64-pc-windows-gnullvm` with llvm-mingw, on Windows
/// too.
fn refuse_msvc() {
    if std::env::var("CARGO_CFG_TARGET_ENV").as_deref() == Ok("msvc") {
        panic!(
            "the physics kernels need clang, not MSVC's compiler (inline asm, GNU C): Longshot is built for \
             x86_64-pc-windows-gnullvm with tools.lock's llvm-mingw, which `python -I scripts/dev.py cargo -- ...` \
             gives cargo (docs/dev/setup.md, \"Windows\")"
        );
    }
}
