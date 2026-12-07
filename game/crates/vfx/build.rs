//! The kernels' C (kernels/*.c), on the native areas' one rule (`native_build`'s crate docs): clang, at the game's CPU
//! level. The kernels use MXCSR across floating-point operations, and clang keeps their order. No kernel is built above
//! the game's level: with no `-Ctarget-cpu` (a crate's own `cargo test`) they are built for the target's baseline, where
//! `vfx_fast_build()` reports 0, so the pieces that need x86-64-v3 decline every call (`isa`) and it runs translated.
#[allow(dead_code)]
#[path = "src/layout.rs"]
mod layout;

fn main() {
    let mut build = cc::Build::new();
    native_build::use_clang(&mut build, "vfx");
    // The kernels' guest addresses (VFX_<name>) come from src/layout.rs as defines, so the kernel headers include
    // nothing from outside the game's folders (tests/test_game_boundary.py).
    for (name, address) in layout::IMAGE_LAYOUT {
        build.define(&format!("VFX_{name}"), format!("{address:#x}ULL").as_str());
    }
    println!("cargo:rerun-if-changed=src/layout.rs");
    build.std("gnu11").flag("-ffp-contract=off").flag("-fno-strict-aliasing").opt_level(2).warnings(false);
    native_build::at_game_level(&mut build);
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
