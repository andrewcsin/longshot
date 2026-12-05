//! Compile the specification kernels with the game's floating-point and CPU settings.
fn main() {
    assert_ne!(std::env::var("CARGO_CFG_TARGET_ENV").as_deref(), Ok("msvc"), "bounds requires llvm-mingw on Windows");
    // The model box and rotation kernels save and restore MXCSR. Use their gated Clang build.
    let mut build = cc::Build::new();
    let tool = build.get_compiler();
    if !tool.is_like_clang() {
        // A build may name GCC even on a system whose cc is Clang.
        let system_cc = cc::Build::new().compiler("cc").cargo_warnings(false).get_compiler();
        build.compiler(if system_cc.is_like_clang() { "cc" } else { "clang" });
    }
    build.std("gnu11").flag("-ffp-contract=off").flag("-fno-strict-aliasing").flag("-fno-exceptions").opt_level(2);
    if std::env::var("CARGO_CFG_TARGET_ARCH").as_deref() == Ok("x86_64") {
        let flags = std::env::var("CARGO_ENCODED_RUSTFLAGS").unwrap_or_default();
        let flags = flags.replace("-C\x1f", "-C");
        let cpu =
            flags.split('\x1f').filter_map(|f| f.strip_prefix("-Ctarget-cpu=")).next_back().unwrap_or("x86-64-v3");
        build.flag(format!("-march={cpu}"));
    }
    for file in ["box/bounds_kernels.c", "bsphere/bounds_bsphere.c", "sphere/bounds_sphere.c"] {
        build.file(format!("kernels/{file}"));
    }
    if std::env::var_os("CARGO_FEATURE_ROTATION").is_some() {
        build.file("kernels/rot/bounds_rot.c");
    }
    println!("cargo:rerun-if-changed=kernels");
    println!("cargo:rerun-if-env-changed=CARGO_ENCODED_RUSTFLAGS");
    build.file("kernels/layout.c");
    build.compile("bounds_kernels");
}
