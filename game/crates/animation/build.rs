//! The animation kernels (`kernels/*.c`, C written from the specs in docs/dev/reference/native-animation/) compiled
//! into this crate, so they reach the game inside `liblongshot_rs.a` with the Rust that calls them.
//!
//! One file a kit ([`KERNELS`]): a piece is dropped by taking its file out of the list (with its module in `src/` and
//! its sites), the others untouched. Plain C (gnu11): SSE and AVX intrinsics, MXCSR read and put back; of the C
//! library only `setjmp`/`longjmp`, which the model pass leaves on a decline with. No contraction of products into
//! sums (the specs round each product apart from its sum unless they say "fused"), no strict aliasing (the kernels
//! read guest bytes through casts).
//!
//! Compiler and CPU level as `native-build` gives them to every native area (its crate docs): clang
//! ([`native_build::use_clang`]), at the game's CPU level, the target's baseline when cargo has no `-Ctarget-cpu`
//! ([`native_build::at_game_level`]). No kernel is built above that level: the rotations, curves and palette kernels
//! answer only where the build has SSE4.1 and FMA (each declines every call otherwise, as its spec says, so a baseline
//! build declines them all); the world and bone kernels answer at any level (their fused steps computed exactly
//! without the instruction).

/// The kernels, one a kit: the blends and the rotation rows (three entry points), one bone's curves, the skinning
/// palette's loops, the world matrices, the bone matrices, and a model's whole pass (which calls the blends and the
/// rows kernels for the cases its own paths leave).
const KERNELS: &[&str] = &[
    "kernels/anim_rotations.c",
    "kernels/anim_curves.c",
    "kernels/anim_palette.c",
    "kernels/anim_world.c",
    "kernels/anim_bones.c",
    "kernels/anim_pass.c",
];

fn main() {
    let mut b = cc::Build::new();
    b.std("gnu11").flag("-ffp-contract=off").flag("-fno-strict-aliasing").opt_level(2).warnings(false);
    native_build::at_game_level(&mut b);
    native_build::use_clang(&mut b, "animation");
    // The model pass leaves on a decline with `longjmp`, inside its own C frames. mingw's default `longjmp` unwinds
    // through Windows' exception tables (about 1,400 ns a decline, measured); this names its plain one, which puts
    // the saved registers back (about 35 ns). Other targets' headers do not read it.
    b.define("__USE_MINGW_SETJMP_NON_SEH", None);
    b.files(KERNELS);
    // (the interfaces' sizes and offsets, which the Rust side is checked against: src/ffi.rs)
    b.file("kernels/layout.c");
    println!("cargo:rerun-if-changed=kernels");
    b.compile("animation_kernels");
}
