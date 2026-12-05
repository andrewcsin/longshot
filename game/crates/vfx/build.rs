//! The kernels use MXCSR across floating-point operations. Use clang for its ordering of those operations.
#[allow(dead_code)]
#[path = "src/layout.rs"]
mod layout;

fn main() {
    let target = std::env::var("TARGET").unwrap();
    assert!(!target.ends_with("msvc"), "vfx needs the game's clang toolchain");
    let mut build = cc::Build::new();
    // GCC may move floating operations across MXCSR changes. Use the target clang
    // supplied by the builder, or the clang on PATH when cc selected GCC.
    if !build.try_get_compiler().is_ok_and(|tool| tool.is_like_clang()) {
        println!("cargo:warning=vfx needs clang for MXCSR ordering; trying clang on PATH");
        build.compiler("clang");
    }
    assert!(build.get_compiler().is_like_clang(), "vfx needs clang for MXCSR ordering");
    let out = std::path::PathBuf::from(std::env::var_os("OUT_DIR").unwrap());
    let header: String = layout::IMAGE_LAYOUT
        .iter()
        .map(|(name, address)| format!("#define VFX_{name} UINT64_C({address:#x})\n"))
        .collect();
    std::fs::write(out.join("vfx_image_layout.h"), header).unwrap();
    println!("cargo:rerun-if-changed=src/layout.rs");
    build.include(out);
    build.std("gnu11").flag("-ffp-contract=off").flag("-fno-strict-aliasing").opt_level(2).warnings(false);
    if target.starts_with("x86_64") {
        build.flag(format!("-march={}", target_cpu()));
    }
    let mut power = build.clone();
    power.file("kernels/gravity_library_power.c").flag("-fno-builtin");
    for unit in [
        "vfx_gravity",
        "vfx_create",
        "vfx_pemit",
        "vfx_ecalc",
        "vfx_erows",
        "vfx_emission",
        "vfx_velocity",
        "environment",
    ] {
        build.file(format!("kernels/{unit}.c"));
    }
    println!("cargo:rerun-if-changed=kernels");
    build.compile("vfx_kernels");
    power.compile("gravity_power");
}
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
