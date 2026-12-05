//! Build the dispatcher at the baseline ISA so a machine without v3 can decline before calling the maths.
fn build(march: &str) -> cc::Build {
    let mut b = cc::Build::new();
    if !b.get_compiler().is_like_clang() {
        b.compiler("clang");
    }
    b.std("gnu11").opt_level(2).flag(format!("-march={march}")).flag("-ffp-contract=off").warnings(false);
    b
}

fn main() {
    println!("cargo:rerun-if-changed=maths.h");
    println!("cargo:rerun-if-changed=maths.c");
    println!("cargo:rerun-if-changed=vendor");
    build("x86-64").file("maths.c").compile("longshot_libm_dispatch");
    let mut arm = build("x86-64-v3");
    arm.flag("-fno-builtin")
        .flag("-include")
        .flag("vendor/prefix_or.h")
        .define("HAVE_FAST_ROUND", "1")
        .define("HAVE_FAST_LROUND", "1")
        .define("USE_GLIBC_ABI", "0");
    for name in [
        "cosf",
        "exp2f",
        "exp2f_data",
        "expf",
        "log2f",
        "log2f_data",
        "logf",
        "logf_data",
        "math_errf",
        "powf",
        "powf_log2_data",
        "sincosf",
        "sincosf_data",
        "sinf",
    ] {
        arm.file(format!("vendor/or/{name}.c"));
    }
    arm.compile("longshot_libm_arm");
    let mut musl = build("x86-64-v3");
    musl.flag("-fno-builtin")
        .flag("-include")
        .flag("vendor/prefix_musl.h")
        .flag("-fno-strict-aliasing")
        .flag("-frounding-math")
        .flag("-fexcess-precision=standard");
    for name in
        ["__rem_pio2_large", "__rem_pio2f", "__tandf", "acos", "acosf", "asinf", "atan2f", "atanf", "log10f", "tanf"]
    {
        musl.file(format!("vendor/musl/{name}.c"));
    }
    musl.compile("longshot_libm_musl");
}
