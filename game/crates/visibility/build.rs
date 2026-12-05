//! Build the spec-written C kernel for the same CPU level as the game's Rust.

fn main() {
    let mut build = cc::Build::new();
    if !build.try_get_compiler().is_ok_and(|compiler| compiler.is_like_clang()) {
        build.compiler("clang");
    }
    build
        .std("c11")
        .flag("-fno-exceptions")
        .flag("-ffp-contract=off")
        .opt_level(2)
        .file("kernels/visibility_kernels.c");
    if std::env::var("CARGO_CFG_TARGET_ARCH").as_deref() == Ok("x86_64") {
        build.flag(format!("-march={}", target_cpu()));
    }
    println!("cargo:rerun-if-changed=kernels");
    build.compile("visibility_kernels");
}

fn target_cpu() -> String {
    println!("cargo:rerun-if-env-changed=CARGO_ENCODED_RUSTFLAGS");
    let flags = std::env::var("CARGO_ENCODED_RUSTFLAGS").unwrap_or_default();
    let mut words = flags.split('\x1f');
    let mut cpu = "x86-64-v3";
    while let Some(word) = words.next() {
        let contents = if word == "-C" { words.next() } else { word.strip_prefix("-C") };
        if let Some(value) = contents.and_then(|flag| flag.strip_prefix("target-cpu=")) {
            cpu = value;
        }
    }
    cpu.to_owned()
}
