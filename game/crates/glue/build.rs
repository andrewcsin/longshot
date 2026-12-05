//! Compile the spec-written C kernels for the CPU level the builder gives the game's Rust.

fn main() {
    if std::env::var("CARGO_CFG_TARGET_ENV").as_deref() == Ok("msvc") {
        panic!("glue's kernels need clang or GCC; use dev.py cargo for Longshot's llvm-mingw target");
    }
    let mut build = cc::Build::new();
    build
        .std("gnu11")
        .flag("-fno-exceptions")
        .flag("-ffp-contract=off")
        .flag("-fno-strict-aliasing")
        .opt_level(2)
        .file("kernels/glue_kernels.c");
    if std::env::var("CARGO_CFG_TARGET_ARCH").as_deref() == Ok("x86_64") {
        build.flag(format!("-march={}", target_cpu()));
    }
    println!("cargo:rerun-if-changed=kernels");
    build.compile("glue_kernels");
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
