//! Compile the specification kernels with the game's floating-point settings, with clang at the game's CPU level
//! (`native_build`: the target's baseline when cargo has no `-Ctarget-cpu`). No kernel here is built above that level,
//! so nothing needs a CPU check. The model-box kernel saves and restores MXCSR, which is why the kernels take clang.
fn main() {
    let mut build = cc::Build::new();
    native_build::use_clang(&mut build, "bounds");
    native_build::at_game_level(&mut build);
    build.std("gnu11").flag("-ffp-contract=off").flag("-fno-strict-aliasing").flag("-fno-exceptions").opt_level(2);
    for file in ["box/bounds_kernels.c", "bsphere/bounds_bsphere.c"] {
        build.file(format!("kernels/{file}"));
    }
    if std::env::var_os("CARGO_FEATURE_ROTATION").is_some() {
        build.file("kernels/rot/bounds_rot.c");
    }
    println!("cargo:rerun-if-changed=kernels");
    build.file("kernels/layout.c");
    build.compile("bounds_kernels");
}
