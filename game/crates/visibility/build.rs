//! Build the spec-written C kernel with the gate's flags, with clang at the game's CPU level (`native_build`, whose
//! crate docs give the rule): the game's `-Ctarget-cpu`, else the target's baseline. The kernel has no build for a
//! higher level of its own, so nothing above the baseline is reachable without one.

fn main() {
    let mut build = cc::Build::new();
    native_build::use_clang(&mut build, "visibility");
    native_build::at_game_level(&mut build);
    build
        .std("gnu11")
        .flag("-ffp-contract=off")
        .flag("-fno-strict-aliasing")
        .opt_level(2)
        .warnings(true)
        .extra_warnings(true)
        .warnings_into_errors(true)
        .file("kernels/visibility_kernels.c");
    println!("cargo:rerun-if-changed=kernels");
    build.compile("visibility_kernels");
}
