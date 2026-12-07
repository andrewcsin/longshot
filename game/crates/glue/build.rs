//! Compile the spec-written C kernels with clang at the game's CPU level (`native_build`: the given compiler when it is
//! clang, else the game's build's clang; `-march` the game's `-Ctarget-cpu`, the target's baseline without one). No
//! kernel here is built above that level: none needs a CPU check.

fn main() {
    println!("cargo:rerun-if-changed=kernels");
    let mut build = kernel();
    build.clone().file("kernels/glue_kernels.c").compile("glue_kernels");

    // Clang's strict FP model lowers arithmetic to constrained operations. The damping kernel changes
    // MXCSR, and those operations must stay between the environment change and its restoration.
    build.flag("-ffp-model=strict").flag("-Wno-unused-function").file("kernels/glue_damping.c").compile("glue_damping");
}

fn kernel() -> cc::Build {
    let mut build = cc::Build::new();
    native_build::use_clang(&mut build, "glue");
    native_build::at_game_level(&mut build);
    build.std("gnu11").flag("-fno-exceptions").flag("-ffp-contract=off").flag("-fno-strict-aliasing").opt_level(2);
    build
}
