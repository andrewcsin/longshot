//! The physics kernels (`kernels/physics_*.c`, C written from the specs in docs/dev/reference/native-physics/)
//! compiled into this crate, so they reach the game inside `liblongshot_rs.a` with the Rust that calls them.
//!
//! One file a kit ([`KERNELS`]): a piece is dropped by taking its file out of the list (with its module in `src/`, its
//! line in `src/lib.rs`'s `ENGINE` and its site), the others untouched. Plain C (gnu11) that needs no runtime: SSE and
//! AVX intrinsics, MXCSR read and put back. No contraction of products into sums (the specs round each product apart
//! from its sum), no strict aliasing (the kernels read guest bytes through casts).
//!
//! Clang, at the game's CPU level: `native_build`'s rule (its crate docs say it in full). `use_clang` builds them with
//! clang whatever compiler the rest of the build is given (four of the kernels read the x86 float control, MXCSR, and
//! put it back, three of them setting it for a stretch, and they were proven as clang builds them); `at_game_level`
//! builds them for the level the Rust of the game is built for, the target's baseline when cargo has none (a crate's
//! own tests). Each kernel is exact at x86-64 and at x86-64-v3 (its interface asks both), and none is built for a level
//! of its own: nothing above the target's baseline is reachable without a `-Ctarget-cpu` that allows it.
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

/// The kernels' compile: gnu11, -O2, no contraction, no strict aliasing, the game's CPU level, clang
/// (`native_build`); `strict` adds `-ffp-model=strict` before the no-contraction flag (the [`FENV`] kernels).
fn build(strict: bool) -> cc::Build {
    let mut b = cc::Build::new();
    b.std("gnu11");
    if strict {
        b.flag("-ffp-model=strict");
    }
    b.flag("-ffp-contract=off").flag("-fno-strict-aliasing").opt_level(2).warnings(false);
    native_build::at_game_level(&mut b);
    native_build::use_clang(&mut b, "physics");
    b
}
