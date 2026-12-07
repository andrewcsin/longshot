//! The crowd kernels (`kernels/crowd_kernels.c`, C written from the specs in docs/dev/reference/native-crowd/) compiled
//! into this crate, so they reach the game inside `liblongshot_rs.a` with the Rust that calls them.
//!
//! Plain C (gnu11) that needs no runtime: SSE2 intrinsics, the float environment read and set with inline asm, the
//! signalling compares in inline asm. No contraction of products into sums (`-ffp-contract=fast` would override the
//! kernel's own pragma), no strict aliasing (the kernel reads guest bytes through casts).
//!
//! The compiler and the CPU level are `native_build`'s one rule: always clang, at the game's level (its
//! `-Ctarget-cpu`), the target's baseline when cargo has none. The kernel picks its AVX and SSE4.1 forms at compile
//! time where the level has them, its SSE2 ones otherwise: nothing above the level it is built for is ever reached.

fn main() {
    let mut b = cc::Build::new();
    b.std("gnu11").flag("-ffp-contract=off").flag("-fno-strict-aliasing").opt_level(2).warnings(false);
    native_build::use_clang(&mut b, "crowd");
    native_build::at_game_level(&mut b);
    b.file("kernels/crowd_kernels.c");
    // (the interface's sizes and offsets and the header's addresses, which the Rust side is checked against: src/ffi.rs)
    b.file("kernels/layout.c");
    println!("cargo:rerun-if-changed=kernels");
    b.compile("crowd_kernels");
}
