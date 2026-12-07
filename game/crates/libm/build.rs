//! The dispatcher changes MXCSR. Clang honours FENV_ACCESS and keeps floating operations inside that scope.
//!
//! Every unit is built with clang (`native_build::use_clang`, the rule the native areas share: the crate docs of
//! `native-build` say it in full). The levels are the crate's own, not the game's: the Arm and musl units are built
//! for `x86-64-v3` under names of their own (`libm_or_*`, `libm_mu_*`), and the dispatch (`maths.c`) for baseline
//! `x86-64`; the dispatch checks the CPU (`has_v3`) before it calls any of them, and declines the call otherwise.
use std::{env, fs, path::Path};

fn build(march: &str) -> cc::Build {
    let mut b = cc::Build::new();
    native_build::use_clang(&mut b, "libm");
    b.std("gnu11").opt_level(2).flag(format!("-march={march}")).flag("-ffp-contract=off");
    b
}

// Upstream uses quoted includes next to its sources. Assemble the translation units with the local
// overrides in one directory so even an unchanged sinf.c includes the adapted sincosf.h.
fn library(mut b: cc::Build, group: &str, upstream: &str, name: &str) {
    let upstream = Path::new("../../../third_party").join(upstream);
    println!("cargo:rerun-if-changed={}", upstream.display());
    let local = Path::new("vendor").join(group);
    let out = Path::new(&env::var_os("OUT_DIR").unwrap()).join(group);
    fs::create_dir_all(&out).unwrap();
    let mut units = Vec::new();
    for file in fs::read_dir(upstream).unwrap() {
        let file = file.unwrap();
        let mut source = local.join(file.file_name());
        if !source.is_file() {
            source = file.path();
        }
        let dest = out.join(file.file_name());
        fs::copy(source, &dest).unwrap();
        if dest.extension().is_some_and(|ext| ext == "c") {
            units.push(dest);
        }
    }
    units.sort();
    b.files(units).include(local).warnings(false).flag("-fno-builtin").compile(name);
}

fn main() {
    println!("cargo:rerun-if-changed=maths.h");
    println!("cargo:rerun-if-changed=maths.c");
    println!("cargo:rerun-if-changed=vendor");
    build("x86-64").flag("-frounding-math").file("maths.c").compile("longshot_libm_dispatch");
    let mut arm = build("x86-64-v3");
    arm.flag("-include")
        .flag("vendor/prefix_or.h")
        .define("HAVE_FAST_ROUND", "1")
        .define("HAVE_FAST_LROUND", "1")
        .define("USE_GLIBC_ABI", "0");
    library(arm, "or", "arm-optimized-routines/math", "longshot_libm_arm");
    let mut musl = build("x86-64-v3");
    musl.flag("-include")
        .flag("vendor/prefix_musl.h")
        .flag("-fno-math-errno")
        .flag("-fno-strict-aliasing")
        .flag("-frounding-math")
        .flag("-fexcess-precision=standard");
    library(musl, "musl", "musl/src/math", "longshot_libm_musl");
}
