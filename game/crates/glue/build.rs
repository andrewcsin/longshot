//! Compile the spec-written C kernels for the CPU level the builder gives the game's Rust.

fn main() {
    if std::env::var("CARGO_CFG_TARGET_ENV").as_deref() == Ok("msvc") {
        panic!("glue's kernels need clang or GCC; use dev.py cargo for Longshot's llvm-mingw target");
    }
    println!("cargo:rerun-if-changed=kernels");
    kernel().file("kernels/glue_kernels.c").compile("glue_kernels");

    // The damping kernel changes MXCSR around its floating-point work. Keep clang's ordering of those changes.
    let mut damping = kernel();
    if !damping.get_compiler().is_like_clang() {
        damping.compiler("clang");
    }
    assert!(damping.get_compiler().is_like_clang(), "the cloth damping kernel requires clang");
    // The compiler's ISA-specific branches leave different static helpers unused.
    damping.flag("-Wno-unused-function").file("kernels/glue_damping.c").compile("glue_damping");
}

fn kernel() -> cc::Build {
    let mut build = cc::Build::new();
    build.std("gnu11").flag("-fno-exceptions").flag("-ffp-contract=off").flag("-fno-strict-aliasing").opt_level(2);
    if std::env::var("CARGO_CFG_TARGET_ARCH").as_deref() == Ok("x86_64") {
        build.flag(format!("-march={}", target_cpu()));
    }
    build
}

fn target_cpu() -> String {
    println!("cargo:rerun-if-env-changed=CARGO_ENCODED_RUSTFLAGS");
    let flags = std::env::var("CARGO_ENCODED_RUSTFLAGS").unwrap_or_default();
    let mut words = flags.split('\x1f');
    let mut cpu = "x86-64-v3";
    while let Some(word) = words.next() {
        if let Some(value) = word.strip_prefix("-Ctarget-cpu=") {
            cpu = value;
        } else if word == "-C"
            && let Some(value) = words.next().and_then(|word| word.strip_prefix("target-cpu="))
        {
            cpu = value;
        }
    }
    cpu.to_owned()
}
